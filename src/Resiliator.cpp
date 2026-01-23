#include "Resiliator.h"
#include "V3EmitCFunc.h"

int Resiliator::maxEmittedTargets = 0;

class ResiliatorError : public std::runtime_error {
public:
    explicit ResiliatorError(const std::string& msg) 
        : std::runtime_error("Resiliator reports the following error:\n\n\t"
                             + msg + "\n") {}
};

bool AstVarRef::isNbaTarget()
{
    return this->varp()->isNbaTarget();
}

void AstVarRef::isNbaTarget(bool isTarget)
{
    this->varp()->isNbaTarget(isTarget);
}

AstNodeBiop* Resiliator::NbaTargetsWithSelectorsVisitor::isIndexing(AstNode* nodep)
{
    if (AstNodeBiop* biopp = VN_CAST(nodep, NodeBiop))
        if (!m_outerp->emitSimpleOk(biopp))
            return biopp;

    return nullptr;
}

AstNodeDType* Resiliator::NbaTargetsWithSelectorsVisitor::hasNbaTargetAsChild(AstNode* nodep, Resiliator::SelectorInfo& info)
{
    if (!nodep)
        return nullptr;
    
    if (AstVarRef* vrefp = VN_CAST(nodep, VarRef)) {
        if (vrefp->isNbaTarget())
            return vrefp->varp()->dtypep()->skipRefp();

        return nullptr;
    }

    // Indexing nodes
    if (AstNodeBiop* biopp = isIndexing(nodep)) {
        AstNodeDType* childDTypep = hasNbaTargetAsChild(biopp->lhsp(), info);

        if (!childDTypep)
            return nullptr;

        info.idxPtrs.emplace_back(biopp->rhsp());

        // Don't handle indexed basic dtypes (#bits > 64) here
        if (AstBasicDType* basicp = VN_CAST(childDTypep, BasicDType))
            return basicp;
        
        // Packed structs/unions are essentially basic dtypes
        if (AstNodeUOrStructDType* UOrSp = VN_CAST(childDTypep, NodeUOrStructDType))
            return UOrSp;

        // Handle non-basic dtypes by taking the subtype
        return childDTypep->subDTypep()->skipRefp();
    }

    // Helper function to deduce the resulting type when a struct/union is accessed
    auto getMemberType = [](AstNodeDType* childDTypep, const string& memberName) -> AstNodeDType* {
        if (AstNodeUOrStructDType* UOrSp = VN_CAST(childDTypep, NodeUOrStructDType)) {
            for (AstMemberDType* itemp = UOrSp->membersp();
                 itemp;
                 itemp = VN_AS(itemp->nextp(), MemberDType)) {

                if (itemp->name() == memberName) {
                    return itemp->subDTypep()->skipRefp();
                }
            }
        }
        return nullptr;
    };

    // Member access with StructSel
    if (AstStructSel* selp = VN_CAST(nodep, StructSel)) {
        AstNodeDType* childDTypep = hasNbaTargetAsChild(selp->fromp(), info);
        return getMemberType(childDTypep, selp->name());
    }
    // Member access with MemberSel
    else if (AstMemberSel* selp = VN_CAST(nodep, MemberSel)) {
        AstNodeDType* childDTypep = hasNbaTargetAsChild(selp->fromp(), info);
        return getMemberType(childDTypep, selp->name());
    }

    return nullptr;
}

void Resiliator::NbaTargetsWithSelectorsVisitor::visit(AstNode* nodep)
{
    Resiliator::SelectorInfo info;
    if (AstNodeDType* dtypep = hasNbaTargetAsChild(nodep, info)) {
        info.dtypep = dtypep;
        m_nbaTargetsWithSelectors.emplace_back(nodep, std::move(info));
        if (AstNodeBiop* biopp = isIndexing(nodep))
            iterate(biopp->rhsp());
    } else {
        iterateChildren(nodep);
    }
}

std::vector<std::pair<AstNode*, Resiliator::SelectorInfo>>& Resiliator::NbaTargetsWithSelectorsVisitor::nbaTargetsWithSelectors()
{
    return m_nbaTargetsWithSelectors;
}

void Resiliator::emitLogLogicHeader()
{
    const string filename = v3Global.opt.makeDir() + "/resiliator_log.h";
    V3OutCFile* ofp = new V3OutCFile(filename);

    ofp->putsHeader();
    ofp->putsGuard();

    ofp->putsNoTracking(
"\n"
"class CycleVec {\n"
"    std::vector<uint32_t> m_data;\n"
"    std::string m_name;\n"
"    int m_index = -1;\n"
"public:\n"
"    std::vector<uint32_t>& data();\n"
"    void name(std::string new_name);\n"
"    std::string name();\n"
"    void index(int new_index);\n"
"    int index();\n"
"    uint32_t getCycle(uint32_t val);\n"
"    void add(uint32_t cycle, bool isRead);\n"
"};\n"
"\n"
"#ifdef RESILIATOR_INSTRUMENT\n"
"\n"
"extern uint32_t g_cycle;\n"
"extern bool g_log_enabled;\n"
"\n"
"struct AlphanumCmp {\n"
"    bool operator()(const std::string& a, const std::string& b) const;\n"
"};\n"
"\n"
"extern std::map<std::string, CycleVec, AlphanumCmp> g_accesses;\n"
"\n"
"void handle_read(std::string signame, int index, std::vector<unsigned int> idxs);\n"
"\n"
"template <typename T, typename S>\n"
"void log_read_impl(T expr_lambda, S sigval, std::string signame, int numbits, std::vector<unsigned int> idxs);\n"
"\n"
"void log_write_impl(std::string signame, int numbits, std::vector<unsigned int> idxs);\n"
"\n"
"#define EXPR_LAMBDA(expr, sig) \\\n"
"    ([&](auto new_val)         \\\n"
"    {                          \\\n"
"        auto old_val = sig;    \\\n"
"        sig = new_val;         \\\n"
"        auto result = (expr);  \\\n"
"        sig = old_val;         \\\n"
"        return result;         \\\n"
"    })\n"
"#define LOG_READ(expr, sig, bits, idxs) \\\n"
"    log_read_impl(EXPR_LAMBDA(expr, sig), sig, #sig, bits, idxs)\n"
"\n"
"// FOREACH macro helpers for logging of reads\n"
"#define FE_0(expr)\n"
"#define FE_1(expr, sig, bits, idxs) LOG_READ(expr, sig, bits, idxs),\n"
    );

    // Output needed FOREACH helper macros of the form:
    // "#define FE_<i>(expr, sig, bits, idxs, ...) LOG_READ(expr, sig, bits, idxs), FE_<i-1>(expr, __VA_ARGS__)\n"
    for (int i = 2; i <= maxEmittedTargets; ++i) {
        ofp->putsNoTracking(
            "#define FE_" + cvtToStr(i) + "(expr, sig, bits, idxs, ...) "
            "LOG_READ(expr, sig, bits, idxs), FE_" + cvtToStr(i-1)
            + "(expr, __VA_ARGS__)\n"
        );
    }

    ofp->putsNoTracking(
        "\n"
        "#define ERR(expr, ...) []{ static_assert(false, \"FOR_EACH expects "
            "arguments in triplets (signal, bits, indices) after expr. "
            "Expression was \"#expr\", \"#__VA_ARGS__); }()\n"
        "#define GET_MACRO(a0,b0,c0"
    );

    // Output GET_MACRO content, which counts the arguments.
    // Counters have the form: ",a<i>,b<i>,c<i>"
    for (int i = 1; i <= maxEmittedTargets; ++i) {
        std::string si = cvtToStr(i);
        ofp->putsNoTracking(",a" + si + ",b" + si + ",c" + si);
    }

    ofp->putsNoTracking(
        ",name,...) name \n"
        "#define FOR_EACH(expr, ...) \\\n"
        "    GET_MACRO(_0,##__VA_ARGS__,"
    );

    // Output content from the GET_MACRO call, with the form: "ERR,ERR,FE_<i>,"
    for (int i = maxEmittedTargets; i >= 0; --i) {
        ofp->putsNoTracking("ERR,ERR,FE_" + cvtToStr(i) + ",");
    }

    ofp->putsNoTracking(
") \\\n"
"    (expr, ##__VA_ARGS__)\n"
"#define LOG_READS(expr, ...) (FOR_EACH(expr, ##__VA_ARGS__) expr)\n"
"#define LOG_WRITE(sig, bits, idxs, ...) (log_write_impl(#sig, bits, idxs), LOG_READS(sig, ##__VA_ARGS__))\n"
"\n"
"#else // #ifdef RESILIATOR_INSTRUMENT\n"
"\n"
"#define LOG_READS(expr, ...) expr\n"
"#define LOG_WRITE(sig, ...) sig\n"
"\n"
"#endif // RESILIATOR_INSTRUMENT\n"
    );

    ofp->putsEndGuard();

    delete ofp;
}

void Resiliator::emitLogLogicSource()
{
    const string filename = v3Global.opt.makeDir() + "/resiliator_log.cpp";
    V3OutCFile* ofp = new V3OutCFile(filename);

    // Register the file
    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofp->putsHeader();

    ofp->putsNoTracking(
"\n"
"#define READ_MASK (1 << 31) // Is read access\n"
"#define WRITE_MASK (1 << 30) // Is write access\n"
"#define READ_FIRST_MASK (1 << 29) // If read and write access: Is read first?\n"
"#define CYCLE_MASK 0x1fffffff\n"
"\n"
"std::vector<uint32_t>& CycleVec::data() {\n"
"    return m_data;\n"
"}\n"
"\n"
"void CycleVec::name(std::string new_name) {\n"
"    m_name = new_name;\n"
"}\n"
"\n"
"std::string CycleVec::name() {\n"
"    return m_name;\n"
"}\n"
"\n"
"void CycleVec::index(int new_index) {\n"
"    m_index = new_index;\n"
"}\n"
"\n"
"int CycleVec::index() {\n"
"    return m_index;\n"
"}\n"
"\n"
"uint32_t CycleVec::getCycle(uint32_t val) {\n"
"    return val & CYCLE_MASK;\n"
"}\n"
"\n"
"void CycleVec::add(uint32_t cycle, bool isRead) {\n"
"    if (m_data.empty() || getCycle(m_data.back()) != cycle) {\n"
"        m_data.push_back(cycle | (isRead ? READ_MASK : WRITE_MASK));\n"
"        return;\n"
"    }\n"
"    uint32_t& prev = m_data.back();\n"
"    if ((prev & READ_MASK) && (prev & WRITE_MASK))\n"
"        return;\n"
"    if ((prev & READ_MASK) && !isRead)\n"
"        prev = prev | WRITE_MASK | READ_FIRST_MASK;\n"
"    else if ((prev & WRITE_MASK) && isRead)\n"
"        prev = prev | READ_MASK;\n"
"}\n"
"\n"
"#ifdef RESILIATOR_INSTRUMENT\n"
"\n"
"#include \"resiliator_log.h\"\n"
"#include <iostream>\n" // DONT FORGET THIS + NEXT LINE WHEN REMOVING PRINTS
"\n"
"bool AlphanumCmp::operator()(const std::string& a, const std::string& b) const {\n"
"    size_t i = 0, j = 0;\n"
"    \n"
"    while (i < a.size() && j < b.size()) {\n"
"        // If both characters are digits\n"
"        if (std::isdigit(a[i]) && std::isdigit(b[j])) {\n"
"            // Parse number from a\n"
"            uint64_t val_a = 0;\n"
"            size_t start_a = i;\n"
"            while (i < a.size() && std::isdigit(a[i])) {\n"
"                val_a = val_a * 10 + (a[i] - '0');\n"
"                ++i;\n"
"            }\n"
"\n"
"            // Parse number from b\n"
"            uint64_t val_b = 0;\n"
"            size_t start_b = j;\n"
"            while (j < b.size() && std::isdigit(b[j])) {\n"
"                val_b = val_b * 10 + (b[j] - '0');\n"
"                ++j;\n"
"            }\n"
"\n"
"            // Compare values\n"
"            if (val_a != val_b)\n"
"                return val_a < val_b;\n"
"\n"
"            // Values are equal (e.g. \"1\" vs \"01\") -> fewer characters wins.\n"
"            size_t len_a = i - start_a;\n"
"            size_t len_b = j - start_b;\n"
"            if (len_a != len_b) return len_a < len_b;\n"
"        }\n"
"        // Normal character comparison\n"
"        else {\n"
"            if (a[i] != b[j]) return a[i] < b[j];\n"
"            ++i;\n"
"            ++j;\n"
"        }\n"
"    }\n"
"\n"
"    // If one string is a prefix of the other, the shorter one comes first\n"
"    return a.size() < b.size();\n"
"}\n"
"\n"
"std::map<std::string, CycleVec, AlphanumCmp> g_accesses;\n"
"\n"
"\n"
"std::string prep_name(std::string signame, int index, std::vector<unsigned int> idxs)\n"
"{\n"
"    assert(signame.compare(0, 10, \"vlSelfRef.\") == 0);\n"
"    int open_brackets = 0;\n"
"    std::string result{};\n"
"    std::vector<unsigned int>::iterator cur_idx = idxs.begin();\n"
"\n"
"    for (char c : signame) {\n"
"        if (c == ']') {\n"
"            --open_brackets;\n"
"            if (open_brackets == 0)\n"
"                result += std::to_string(*cur_idx++);\n"
"        }\n"
"        if (open_brackets == 0 && !std::isspace(c))\n"
"            result += c;\n"
"        if (c == '[')\n"
"            ++open_brackets;\n"
"    }\n"
"    result.erase(0, 10); // remove \"vlSelfRef.\"\n"
"\n"
"    return result;\n"
"}\n"
"\n"
"void handle_read(std::string signame, int index, std::vector<unsigned int> idxs)\n"
"{\n"
"    std::string name = prep_name(signame, index, idxs);\n"
"    std::string full_name = name + \"[\" + std::to_string(index) + \"]\";\n"
"\n"
"    g_accesses[full_name].add(g_cycle, /* isRead */ true);\n"
"    g_accesses[full_name].name(name);\n"
"    g_accesses[full_name].index(index);\n"
"\n"
"    return;\n"
"\n"
"    std::cout << \"Read at \" << signame << \" (\" << prep_name(signame, index, idxs) << \"), bit=\" << index << \", idxs={\";\n"
"    bool first = true;\n"
"    for (unsigned int idx : idxs) {\n"
"        if (!first)\n"
"            std::cout << \", \";\n"
"        first = false;\n"
"        std::cout << idx;\n"
"    }\n"
//"    std::cout << \"}\" << \" at time \" << g_contextp->time() << std::endl;\n"
"}\n"
"\n"
"template <typename T, typename S>\n"
"void log_read_impl(T expr_lambda, S sigval, std::string signame, int numbits, std::vector<unsigned int> idxs)\n"
"{\n"
"    if (!g_log_enabled)\n"
"        return;\n"
"    auto real_return = expr_lambda(sigval);\n"
"\n"
"    int index = 0;\n"
"    using UnsignedS = typename std::make_unsigned<S>::type;\n"
"    for (UnsignedS mask = 1; mask && index < numbits; mask <<= 1) {\n"
"        if (expr_lambda(sigval ^ mask) != real_return) {\n"
"            handle_read(signame, index, idxs);\n"
"        }\n"
"        ++index;\n"
"    }\n"
"}\n"
"\n"
"void log_write_impl(std::string signame, int numbits, std::vector<unsigned int> idxs)\n"
"{\n"
"    if (!g_log_enabled)\n"
"        return;\n"
"    for (int i = 0; i < numbits; ++i) {\n"
"        std::string name = prep_name(signame, i, idxs);\n"
"        std::string full_name = name + \"[\" + std::to_string(i) + \"]\";\n"
"\n"
"        g_accesses[full_name].add(g_cycle, /* isRead */ false);\n"
"        g_accesses[full_name].name(name);\n"
"        g_accesses[full_name].index(i);\n"
"    }\n"
"\n"
"    return;\n"
"\n"
"    std::cout << \"Write at \" << signame << \" (\" << prep_name(signame, 42, idxs) << \"), #bits=\" << numbits << \", idxs={\";\n"
"    bool first = true;\n"
"    for (unsigned int idx : idxs) {\n"
"        if (!first)\n"
"            std::cout << \", \";\n"
"        first = false;\n"
"        std::cout << idx;\n"
"    }\n"
//"    std::cout << \"}\" << \" at time \" << g_contextp->time() << std::endl;\n"
"}\n"
"\n"
"#endif // RESILIATOR_INSTRUMENT\n"
    );

    delete ofp;
}

void Resiliator::emitLogLogic()
{
    emitLogLogicHeader();
    emitLogLogicSource();
}
