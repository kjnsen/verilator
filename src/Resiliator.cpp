// -*- mode: C++; c-file-style: "cc-mode" -*-

#include "Resiliator.h"
#include "V3EmitCBase.h"
#include "V3Os.h"
#include <random>

int Resiliator::maxEmittedTargets = 0;
std::unordered_set<std::string> emittedTargets;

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

bool AstVarRef::isResiliatorTarget()
{
    return this->varp()->isResiliatorTarget();
}

void AstVarRef::isResiliatorTarget(bool isTarget)
{
    this->varp()->isResiliatorTarget(isTarget);
}

AstNodeBiop* Resiliator::isIndexing(AstNode* nodep)
{
    if (AstNodeSel* selp = VN_CAST(nodep, NodeSel))
        return selp;

    // Technically AstSels are indexing, but they are emitted in other ways
    // like VL_SEL_WWII(...) and only for BLOCKTEMPs so far
    /*
    if (AstSel* selp = VN_CAST(nodep, Sel)) {
        std::cout << "FOUND ASTSEL in isIndexing\n";
        std::cout << nodep->name() << "\n";
        std::cout << nodep << "\n";
        std::cout << nodep->dtypep() << "\n";
        nodep->dumpTree(std::cout, "- ");
    }
    */
    if (AstSliceSel* selp = VN_CAST(nodep, SliceSel)) {
        std::cout << "FOUND ASTSLICESEL in isIndexing\n";
        std::cout << nodep->name() << "\n";
        std::cout << nodep << "\n";
        std::cout << nodep->dtypep() << "\n";
        nodep->dumpTree(std::cout, "- ");
    }

    return nullptr;
}

AstNodeDType* Resiliator::TargetsWithSelectorsVisitor::hasTargetAsChild(AstNode* nodep, Resiliator::SelectorInfo& info)
{
    if (!nodep)
        return nullptr;

    if (AstVarRef* vrefp = VN_CAST(nodep, VarRef)) {
        if (vrefp->isResiliatorTarget()) {
            emittedTargets.insert(vrefp->varp()->name());
            return vrefp->varp()->dtypep()->skipRefp();
        }

        return nullptr;
    }

    // Indexing nodes
    if (AstNodeBiop* biopp = isIndexing(nodep)) {
        AstNodeDType* childDTypep = hasTargetAsChild(biopp->lhsp(), info);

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
    auto getMemberType = [](AstNodeDType* childDTypep, const std::string& memberName) -> AstNodeDType* {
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
        AstNodeDType* childDTypep = hasTargetAsChild(selp->fromp(), info);
        return getMemberType(childDTypep, selp->name());
    }
    // Member access with MemberSel
    else if (AstMemberSel* selp = VN_CAST(nodep, MemberSel)) {
        AstNodeDType* childDTypep = hasTargetAsChild(selp->fromp(), info);
        return getMemberType(childDTypep, selp->name());
    }

    return nullptr;
}

void Resiliator::TargetsWithSelectorsVisitor::visit(AstNode* nodep)
{
    Resiliator::SelectorInfo info;
    if (AstNodeDType* dtypep = hasTargetAsChild(nodep, info)) {
        info.dtypep = dtypep;
        m_targetsWithSelectors.emplace_back(nodep, std::move(info));
        if (AstNodeBiop* biopp = isIndexing(nodep))
            iterate(biopp->rhsp());
    } else {
        iterateChildren(nodep);
    }
}

std::vector<std::pair<AstNode*, Resiliator::SelectorInfo>>& Resiliator::TargetsWithSelectorsVisitor::targetsWithSelectors()
{
    return m_targetsWithSelectors;
}

void Resiliator::emitLogLogicHeader()
{
    const std::string filename = v3Global.opt.makeDir() + "/resiliator_log.h";
    V3OutCFile* ofp = new V3OutCFile(filename);

    ofp->putsHeader();
    ofp->putsGuard();

    ofp->putsNoTracking(
R"(
#include <fstream>

enum class EvalPhase
{
    Sequent,
    Comb,
    Idle,
};

extern EvalPhase g_eval_phase;
extern uint32_t g_cycle;
extern bool g_log_enabled;
extern bool g_eval_posedge;
extern std::ofstream g_fd_logging;
extern std::ofstream g_fd_id2name;
extern int g_last_cycle;

#define READ_MASK        (1 << 0) // Is read access
#define WRITE_MASK       (1 << 1) // Is write access
#define WRITE_FIRST_MASK (1 << 2) // If read and write access: Is write first?

struct status_rw {
    uint8_t status;

    status_rw(bool is_read) {
        if (is_read)
            status = READ_MASK;
        else
            status = WRITE_MASK;
    }

    void update(bool is_read) {
        if ((status & READ_MASK) && (status & WRITE_MASK))
            return;
        if (is_read) {
            if (!(status & READ_MASK))
                status |= READ_MASK | WRITE_FIRST_MASK;
        } else {
            if (!(status & WRITE_MASK))
                status |= WRITE_MASK;
        }
    }
};

// Cycle -> [sigid -> Read/Write status flags]
extern std::map<uint32_t, std::unordered_map<uint32_t, status_rw>> g_active_cycles;
// signame -> storage_id (id in output file) and bit index
extern std::unordered_map<std::string, uint32_t> g_storage_id;

extern std::string g_symsp_path;

struct AlphanumCmp {
    bool operator()(const std::string& a, const std::string& b) const;
};

void flush_cycle(uint32_t cycle);

void handle_read(const std::string& signame, int bit_index,
                 std::initializer_list<unsigned int> idxs);

template <typename T>
T log_reads_impl(std::function<T()> expr_func,
                 std::initializer_list<void *> addrs,
                 std::initializer_list<const char *> names,
                 std::initializer_list<int> numbits,
                 std::initializer_list<std::initializer_list<unsigned int>> idxs)
{
    auto real_return = expr_func();
    if (!g_log_enabled)
        return real_return;

    for (int i = 0; i < addrs.size(); ++i) {
        int max_bit_index = *(numbits.begin() + i);
        for (int bit_index = 0; bit_index < max_bit_index; ++bit_index) {
            uint8_t *addr = static_cast<uint8_t *>(*(addrs.begin() + i));
            int byte_offset = bit_index / 8;
            int bit_offset = bit_index % 8;

            // Flip the bit, evaluate expr, undo flip
            addr[byte_offset] ^= 1 << bit_offset;
            auto res = expr_func();
            addr[byte_offset] ^= 1 << bit_offset;

            // Check if it had an effect
            if (res != real_return)
                handle_read(*(names.begin() + i), bit_index, *(idxs.begin() + i));
        }
    }

    return real_return;
}

template <typename T>
auto log_reads(T expr_lambda,
               std::initializer_list<void *> addrs,
               std::initializer_list<const char *> names,
               std::initializer_list<int> numbits,
               std::initializer_list<std::initializer_list<unsigned int>> idxs)
{
    using RetType = decltype(expr_lambda());

    return log_reads_impl<RetType>(std::function<RetType()>(expr_lambda),
                                   addrs, names, numbits, idxs);
}

void log_write_impl(const std::string& signame, int numbits,
                    std::initializer_list<unsigned int> idxs);
void log_write_offset_impl(const std::string& signame, int numbits,
                           std::initializer_list<unsigned int> idxs,
                           int offset);

template <typename T>
T& log_write(T& sigref, const char *signame, int numbits,
             std::initializer_list<unsigned int> idxs)
{
    log_write_impl(signame, numbits, idxs);
    return sigref;
}

template <typename T>
T& log_write_offset(T& sigref, const char *signame, int numbits,
             std::initializer_list<unsigned int> idxs, int offset)
{
    log_write_offset_impl(signame, numbits, idxs, offset);
    return sigref;
}

#define EXPR_LAMBDA(expr) ([&](){return expr;})

#define LIST(...) {__VA_ARGS__}

// FOREACH macro helpers for logging of reads
#define FE_0(expr) expr
#define FE_1(expr, sig, bits, idxs) log_reads(EXPR_LAMBDA(expr), {&sig}, {#sig}, {bits}, {idxs})
)"
    );

    // Output FOREACH helper macros similar to FE_1
    for (int i = 2; i <= maxEmittedTargets; ++i) {
        std::string params = "";
        std::string addrs = "";
        std::string strs = "";
        std::string bits = "";
        std::string idxs = "";

        for (int j = 0; j < i; ++j) {
            std::string num = cvtToStr(j);

            params += ",s" + num + ",b" + num + ",i" + num;
            addrs += "&s" + num + ",";
            strs += "#s" + num + ",";
            bits += "b" + num + ",";
            idxs += "i" + num + ",";
        }
        ofp->putsNoTracking(
            "#define FE_" + cvtToStr(i) + "(expr" + params + ") "
            "log_reads(EXPR_LAMBDA(expr), {" + addrs + "}, {" + strs + "}, "
            "{" + bits + "}, {" + idxs + "})\n"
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
R"() \
    (expr, ##__VA_ARGS__)

#define LOG_READS(expr, ...) expr
#define LOG_WRITE(sig, ...) sig
#define LOG_WRITE_OFFSET(sig, ...) sig
)"
    );

    ofp->putsEndGuard();

    delete ofp;
}

void Resiliator::emitLogLogicSource()
{
    const std::string filename = v3Global.opt.makeDir() + "/resiliator_log.cpp";
    V3OutCFile* ofp = new V3OutCFile(filename);

    // Register the file
    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofp->putsHeader();

    ofp->putsNoTracking(
R"(
#include "resiliator_log.h"

EvalPhase g_eval_phase = EvalPhase::Idle;
std::string g_symsp_path = "";

bool AlphanumCmp::operator()(const std::string& a, const std::string& b) const {
    size_t i = 0, j = 0;

    while (i < a.size() && j < b.size()) {
        // If both characters are digits
        if (std::isdigit(a[i]) && std::isdigit(b[j])) {
            // Parse number from a
            uint64_t val_a = 0;
            size_t start_a = i;
            while (i < a.size() && std::isdigit(a[i])) {
                val_a = val_a * 10 + (a[i] - '0');
                ++i;
            }

            // Parse number from b
            uint64_t val_b = 0;
            size_t start_b = j;
            while (j < b.size() && std::isdigit(b[j])) {
                val_b = val_b * 10 + (b[j] - '0');
                ++j;
            }

            // Compare values
            if (val_a != val_b)
                return val_a < val_b;

            // Values are equal (e.g. "1" vs "01") -> fewer characters wins.
            size_t len_a = i - start_a;
            size_t len_b = j - start_b;
            if (len_a != len_b)
                return len_a < len_b;
        }
        // Normal character comparison
        else {
            if (a[i] != b[j])
                return a[i] < b[j];
            ++i;
            ++j;
        }
    }

    // If one string is a prefix of the other, the shorter one comes first
    return a.size() < b.size();
}

uint32_t highest_cyc_seen = 0;

/*
 * Format (each 32 bit):
 * +-------------------------------------------------------------+
 * | cycle | #sigs | sigid+status_rw 1 | sigid+status_rw 2 | ... |
 * +-------------------------------------------------------------+
 */
void flush_cycle(uint32_t cycle)
{
    auto it = g_active_cycles.find(cycle);
    if (it == g_active_cycles.end())
        return;

    std::unordered_map<uint32_t, status_rw>& data = it->second;

    g_fd_logging.write(reinterpret_cast<const char*>(&cycle), sizeof(cycle));

    uint32_t num_sigs = data.size();
    g_fd_logging.write(reinterpret_cast<const char*>(&num_sigs), sizeof(num_sigs));

    for (const auto& [sig_id, status] : data) {
        uint32_t packed_data = (sig_id << 3) | status.status;
        g_fd_logging.write(reinterpret_cast<const char*>(&packed_data), sizeof(packed_data));
    }

    // Free memory
    g_active_cycles.erase(it);
}

// Track for each storage_id -> has it been accessed (and logged) once
// after the injection window is over
std::unordered_map<uint32_t, bool> accessed_after_window;

void add(std::string& signame, uint32_t index, uint32_t cycle, bool is_read)
{
    std::string full_name = signame + "[" + std::to_string(index) + "]";
    auto it_id = g_storage_id.find(full_name);
    uint32_t id;

    // Assign unique ID to signal name, if it is a new signal
    if (it_id == g_storage_id.end()) {
        g_storage_id[full_name] = g_storage_id.size();
        id = g_storage_id[full_name];
        accessed_after_window[id] = false;
        g_fd_id2name << id << ":" << full_name << std::endl;
    } else {
        id = (*it_id).second;
    }

    // Only log the first access of each signal
    // after the injection window is over
    if (g_last_cycle && cycle > g_last_cycle) {
        if (accessed_after_window[id])
            return;
        else
            accessed_after_window[id] = true;
    }

    // Process the access
    auto& active_cycle = g_active_cycles[cycle];
    auto it_cycles = active_cycle.find(id);
    if (it_cycles == active_cycle.end())
        active_cycle.emplace(id, is_read);
    else
        it_cycles->second.update(is_read);

    // Potentially flush the data to the output file
    if (cycle > highest_cyc_seen) {
        highest_cyc_seen = cycle;

        while (!g_active_cycles.empty()) {
            uint32_t oldest_cycle = g_active_cycles.begin()->first;

            // We never step back by 2 cycles, so we can flush older cycles
            if (oldest_cycle < highest_cyc_seen - 1) {
                flush_cycle(oldest_cycle);
            } else {
                break;
            }
        }
    }
}

std::string prep_name(const std::string& signame,
                      std::initializer_list<unsigned int> idxs)
{
    int open_brackets = 0;
    std::string result{};
    auto cur_idx = idxs.begin();

    for (char c : signame) {
        if (c == ']') {
            --open_brackets;
            if (open_brackets == 0)
                result += std::to_string(*cur_idx++);
        }
        if (open_brackets == 0 && !std::isspace(c))
            result += c;
        if (c == '[')
            ++open_brackets;
    }

    if (signame.compare(0, 10, "vlSelfRef.") == 0) {
        assert(!g_symsp_path.empty() && "g_symsp_path is empty!\n");
        result.replace(0, 10, g_symsp_path);
    } else if (signame.compare(0, 9, "vlSymsp->") == 0)
        result.replace(0, 9, "s->");

    return result;
}

void handle_read(const std::string& signame, int bit_index,
                 std::initializer_list<unsigned int> idxs)
{
    std::string name = prep_name(signame, idxs);

    uint32_t cycle = g_cycle;
    if (!g_eval_posedge && g_eval_phase == EvalPhase::Comb)
        ++cycle;

    add(name, bit_index, cycle, /* is_read */ true);
}

void log_write_offset_impl(const std::string& signame, int numbits,
                           std::initializer_list<unsigned int> idxs,
                           int offset)
{
    if (!g_log_enabled)
        return;

    assert(g_eval_phase != EvalPhase::Comb &&
           "Written to FF in combinatorial eval phase!\n");

    for (int i = offset; i < offset + numbits; ++i) {
        std::string name = prep_name(signame, idxs);

        add(name, i, g_cycle, /* is_read */ false);
    }
}

void log_write_impl(const std::string& signame, int numbits,
                    std::initializer_list<unsigned int> idxs)
{
    log_write_offset_impl(signame, numbits, idxs, 0);
}
)"
    );

    delete ofp;
}

uint64_t Resiliator::randUniqueU64()
{
    static std::unordered_set<uint64_t> alreadySeenNums;
    static std::mt19937_64 gen(0);
    static std::uniform_int_distribution<uint64_t> distrib;

    uint64_t randNum;
    do {
        randNum = distrib(gen) | 1;
    } while (alreadySeenNums.find(randNum) != alreadySeenNums.end());

    alreadySeenNums.insert(randNum);

    return randNum;
}

// dimensions: pair of iteration variable names and dimensions
string Resiliator::emitBasicHashLine(
    const std::string& varNameProtected, const std::string& suffix,
    std::vector<std::pair<std::string, int>> dimensions, HashOfps& ofps,
    bool isResiliatorTarget)
{
    static int hashArrCount = 0;

    std::string out = "hash += (uint64_t)" + varNameProtected + suffix + " * ";

    if (dimensions.empty()) {
        // Extend hash function
        const std::string keyStr = std::to_string(randUniqueU64());
        out += keyStr + "U;\n";

        // Extend FF-to-key map file
        if (isResiliatorTarget) {
            ofps.tmap->puts("g_ff_key_map[reinterpret_cast<uint64_t*>(&(" +
                varNameProtected + suffix + "))] = " + keyStr + "U;\n");
        }
    } else {
        const std::string hashArrName = "hash_arr" + std::to_string(hashArrCount++);

        // Extend hash function
        out += hashArrName;
        for (int i = 0; i < dimensions.size(); ++i)
            out += "[" + dimensions[i].first + "]";
        out += ";\n";

        // Extend hash init function
        ofps.init->puts("file.read(reinterpret_cast<char *>(" + hashArrName +
                        ".data()), sizeof(" + hashArrName + "));\n");

        // Extend hash array declarations
        std::string decl;
        for (int i = 0; i < dimensions.size(); ++i)
            decl += "std::array<";
        decl += "uint64_t";
        for (int i = dimensions.size() - 1; i >= 0; --i)
            decl += ", " + std::to_string(dimensions[i].second) + ">";
        decl += " " + hashArrName + ";\n";
        ofps.arrs->puts(decl);
        ofps.h->puts("extern " + decl);

        // Extend hash keys file
        int numKeys = 1;
        for (int i = 0; i < dimensions.size(); ++i)
            numKeys *= dimensions[i].second;
        for (int i = 0; i < numKeys; ++i) {
            uint64_t key = randUniqueU64();
            ofps.keys->write(reinterpret_cast<const char *>(&key), sizeof(key));
        }

        // Extend FF-to-key map file
        if (isResiliatorTarget) {
            for (int i = 0; i < dimensions.size(); ++i) {
                const std::string& ivar = dimensions[i].first;
                ofps.tmap->puts("for (int " + ivar + " = 0; " + ivar + " < " +
                    cvtToStr(dimensions[i].second) + "; ++" + ivar + ") {\n");
            }
            ofps.tmap->puts("g_ff_key_map[reinterpret_cast<uint64_t*>(&(" +
                varNameProtected + suffix + "))] = " + hashArrName);
            for (int i = 0; i < dimensions.size(); ++i)
                ofps.tmap->puts("[" + dimensions[i].first + "]");
            ofps.tmap->puts(";\n");
            for (int i = 0; i < dimensions.size(); ++i)
                ofps.tmap->puts("}\n");
        }
    }

    return out;
}

string Resiliator::emitVarHashRecurse(
    const AstVar* varp, const std::string& varNameProtected,
    AstNodeDType* dtypep, int depth, const std::string& suffix,
    std::vector<std::pair<std::string, int>> dimensions, HashOfps& ofps)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        UASSERT_OBJ(adtypep->hi() >= adtypep->lo(), varp,
                    "Should have swapped msb & lsb earlier.");
        const std::string ivar = "__Vi"s + cvtToStr(depth);
        const int numElements = adtypep->elementsConst();
        const std::string pre = ("for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
                            + cvtToStr(numElements) + "; ++" + ivar + ") {\n");
        dimensions.emplace_back(ivar, numElements);
        const std::string below
            = emitVarHashRecurse(varp, varNameProtected, adtypep->subDTypep(),
                                 depth + 1, suffix + "[" + ivar + "]",
                                 dimensions, ofps);
        const std::string post = "}\n";
        return below.empty() ? "" : pre + below + post;
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        std::string literal;
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            const std::string line = emitVarHashRecurse(
                varp, varNameProtected + suffix + "." + itemp->nameProtect(),
                itemp->dtypep(), depth + 1, "", dimensions, ofps);
            if (!line.empty()) literal += line;
        }
        return literal;
    } else if (basicp &&
                (basicp->keyword() == VBasicDTypeKwd::STRING ||
                 basicp->isForkSync() ||
                 basicp->isProcessRef() ||
                 basicp->isDelayScheduler() ||
                 basicp->isTriggerScheduler() ||
                 basicp->isDynamicTriggerScheduler() ||
                 basicp->isRandomGenerator() ||
                 basicp->isStdRandomGenerator())) {
        return "";
    } else if (basicp) {
        if (dtypep->isWide()) {
            std::string out;
            const std::string ivar = "__Vi"s + cvtToStr(depth);
            const int numElements = varp->widthWords();
            out += ("for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
                                + cvtToStr(numElements) + "; ++" + ivar + ") {\n");
            dimensions.emplace_back(ivar, numElements);
            out += emitBasicHashLine(varNameProtected, suffix + "[" + ivar + "]",
                                     dimensions, ofps, varp->isResiliatorTarget());
            out += "}\n";
            return out;
        } else {
            return emitBasicHashLine(varNameProtected, suffix, dimensions, ofps,
                                     varp->isResiliatorTarget());
        }
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in hash generator: " << varp->prettyTypeName());
    }
    return "";
}

#if 0
void Resiliator::walkModules(
    AstNodeModule* curModp, const std::string& curPath, HashOfps& ofps)
{
    curModp->foreach([&](AstCell* cellp) {
        if (AstNodeModule* childModp = cellp->modp()) {
            std::string childPath = curPath + cellp->nameProtect() + "->";
            walkModules(childModp, childPath, ofps);
        }
    });

    curModp->foreach([&](AstVar* varp) {
        if (varp->isNbaTarget()) {
            std::string varNameProtect = curPath + varp->nameProtect();
            ofps.cpp->puts(
                emitVarHashRecurse(
                    varp, varNameProtect, varp->dtypep(), 0, "", {}, ofps)
            );
        }
    });
}
#endif

void Resiliator::emitHashLogic()
{
    HashOfps ofps;

    // Create resiliator_hash.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_hash.h";
    ofps.h = new V3OutCFile(filename);

    // Create and register resiliator_hash.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_hash.cpp";
    ofps.cpp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_hash_init.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_hash_init.cpp";
    ofps.init = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_hash_arrays.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_hash_arrays.cpp";
    ofps.arrs = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_hash_targetmap.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_hash_targetmap.cpp";
    ofps.tmap = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create resiliator_hash_keys.bin
    const std::string filenameKeys = v3Global.opt.makeDir() + "/resiliator_hash_keys.bin";
    std::ofstream ofpKeys = std::ofstream(filenameKeys, std::ios::binary);
    ofps.keys = &ofpKeys;

    ofps.h->putsHeader();
    ofps.cpp->putsHeader();
    ofps.init->putsHeader();
    ofps.arrs->putsHeader();
    ofps.tmap->putsHeader();

    ofps.h->puts("\nuint64_t hash_state(const " + EmitCUtil::topClassName() + "* top);\n\n");
    ofps.h->puts("extern std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;\n\n");
    ofps.h->puts("void init_hash_keys();\n");
    ofps.h->puts("void init_ff_key_map(const " + EmitCUtil::topClassName() + "* top);\n\n");

    ofps.cpp->puts("#include \"resiliator_hash.h\"\n\n");
    ofps.cpp->puts("uint64_t hash_state(const " + EmitCUtil::topClassName() + "* top) {\n");
    ofps.cpp->puts("uint64_t hash = 0;\n");
    ofps.cpp->puts(EmitCUtil::symClassName() + "* symsp = top->rootp->vlSymsp;\n");

    ofps.init->puts("#include \"resiliator_hash.h\"\n\n");
    ofps.init->puts("void init_hash_keys() {\n");
    const string filenameKeysAbs = V3Os::filenameRealPath(filenameKeys);
    ofps.init->puts("std::ifstream file = std::ifstream(\"" + filenameKeysAbs + "\", std::ios::binary);\n");
    ofps.init->puts("if (!file.is_open()) {\n");
    ofps.init->puts("throw std::runtime_error(\"Failed to open " + filenameKeysAbs + "\");\n");
    ofps.init->puts("}\n\n");

    ofps.arrs->puts("#include \"resiliator_hash.h\"\n\n");

    ofps.tmap->puts("#include \"resiliator_hash.h\"\n\n");
    ofps.tmap->puts("std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;\n\n");
    ofps.tmap->puts("void init_ff_key_map(const " + EmitCUtil::topClassName() + "* top) {\n");
    ofps.tmap->puts(EmitCUtil::symClassName() + "* symsp = top->rootp->vlSymsp;\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        modp->foreach([&](AstVar* varp) {
            if (!varp->isNbaTarget())
                return;

            std::string varNameProtect =
                "symsp->" + VIdProtect::protectIf(scopep->nameDotless(),
                scopep->protect()) + "." + varp->nameProtect();

            ofps.cpp->puts(
                emitVarHashRecurse(
                    varp, varNameProtect, varp->dtypep(), 0, "", {}, ofps)
            );
        });
    });

#if 0
    AstNodeModule* topModp = nullptr;
    v3Global.rootp()->foreach([&](AstNodeModule* modp) {
        if (modp->isTop())
            topModp = modp;
    });

    if (topModp) {
        walkModules(topModp, "top->rootp->", ofps);
    }
#endif

    ofps.cpp->puts("return hash;\n");
    ofps.cpp->puts("}\n");

    ofps.init->puts("}\n");

    ofps.tmap->puts("}\n");

    delete ofps.h;
    delete ofps.cpp;
    delete ofps.init;
    delete ofps.arrs;
    delete ofps.tmap;
}

int Resiliator::emitFFRecurse(
    const AstVar* varp, const std::string& curStr,
    AstNodeDType* dtypep, V3OutCFile* ofp)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        int num_flops = 0;
        for (int i = 0; i < adtypep->elementsConst(); ++i) {
            num_flops += emitFFRecurse(varp, curStr + "[" + cvtToStr(i) + "]",
                                       adtypep->subDTypep(), ofp);
        }
        return num_flops;
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        int num_flops = 0;
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            num_flops += emitFFRecurse(varp,
                curStr + "." + itemp->nameProtect(), itemp->dtypep(), ofp);
        }
        return num_flops;
    } else if (basicp &&
                (basicp->keyword() == VBasicDTypeKwd::STRING ||
                 basicp->isForkSync() ||
                 basicp->isProcessRef() ||
                 basicp->isDelayScheduler() ||
                 basicp->isTriggerScheduler() ||
                 basicp->isDynamicTriggerScheduler() ||
                 basicp->isRandomGenerator() ||
                 basicp->isStdRandomGenerator())) {
        return 0;
    } else if (basicp) {
        if (dtypep->isWide()) {
            for (int i = 0; i < dtypep->widthMin(); ++i) {
                int word = i / 32;
                int bit = i % 32;
                ofp->puts(curStr);
                ofp->puts("[" + cvtToStr(word) + "]");
                ofp->puts("," + cvtToStr(bit) + "),\n");
            }
        } else {
            for (int i = 0; i < dtypep->widthMin(); ++i) {
                ofp->puts(curStr);
                ofp->puts("," + cvtToStr(i) + "),\n");
            }
        }
        return dtypep->widthMin();
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in FlipFlop generator: " << varp->prettyTypeName());
    }
    return 0;
}

void Resiliator::emitFlops()
{
    // Create resiliator_flops.h
    const std::string filename = v3Global.opt.makeDir() + "/resiliator_flops.h";
    V3OutCFile* ofp = new V3OutCFile(filename);

    ofp->putsHeader();
    ofp->putsGuard();

    ofp->putsNoTracking(
R"(
class FlipFlop {
  public:
    uint64_t *addr;
    uint8_t bit_index; // in range 0-63

    FlipFlop(void *addr, uint8_t bit_index) {
      this->addr = (uint64_t *)addr;
      this->bit_index = bit_index;
    }

    void flip() {
      *addr = *addr ^ (1ULL << this->bit_index);
    }

    uint64_t unflip_for_hash(uint64_t hash) {
      uint64_t unflipped_val = *addr ^ (1ULL << this->bit_index);
      return hash + (unflipped_val - *addr) * g_ff_key_map[addr];
    }

    int get() {
      return !!(*addr & (1ULL << this->bit_index));
    }
};

std::vector<FlipFlop> get_flops(TOP_SYMS_TYPE *s)
{
  std::vector<FlipFlop> flops = {
)");

    int num_flops = 0;

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        modp->foreach([&](AstVar* varp) {
            if (!varp->isResiliatorTarget())
                return;

            std::string varNameProtect =
                "s->" + VIdProtect::protectIf(scopep->nameDotless(),
                scopep->protect()) + "." + varp->nameProtect();
            std::string curStr = "FlipFlop(&" + varNameProtect;

            num_flops += emitFFRecurse(varp, curStr, varp->dtypep(), ofp);
        });
    });

    ofp->putsNoTracking(
R"(  };
  return flops;
}

#define NUM_FLOPS )");
    ofp->puts(cvtToStr(num_flops));

    ofp->putsEndGuard();

    delete ofp;
}

void Resiliator::markEvalFuncsRecurse(AstCFunc* nodep, int depth, bool ignoreSlow)
{
    if (nodep->isTrace() ||
        (nodep->slow() && !ignoreSlow) ||
        nodep->isConstructor() ||
        nodep->isDestructor() ||
        nodep->dpiPure() ||
        nodep->dpiContext() ||
        nodep->dpiExportDispatcher() ||
        nodep->dpiExportImpl() ||
        nodep->dpiImportPrototype() ||
        nodep->dpiImportWrapper()
    ) {
        std::cout << "Excluding " << nodep->name() << " because ";
        std::cout << nodep->isTrace() << "tr ";
        std::cout << nodep->slow() << "sl ";
        std::cout << nodep->isConstructor() << "co ";
        std::cout << nodep->isDestructor() << "de ";
        std::cout << nodep->dpiPure() << "pu ";
        std::cout << nodep->dpiContext() << "ctx ";
        std::cout << nodep->dpiExportDispatcher() << "xd ";
        std::cout << nodep->dpiExportImpl() << "xi ";
        std::cout << nodep->dpiImportPrototype() << "ip ";
        std::cout << nodep->dpiImportWrapper() << "iw ";
        std::cout << std::endl;
        return;
    }

    nodep->isEvalSubFunc(true);
#if 0
    for (int i = 0; i < depth; ++i)
        std::cout << "  ";
    std::cout << "In " << nodep->name() << ":" << std::endl;
#endif
    nodep->foreach([&](AstNodeCCall* callp) {
#if 0
        for (int i = 0; i < depth; ++i)
            std::cout << "  ";
        std::cout << "Calling " << callp->funcp()->name() << std::endl;
#endif
        markEvalFuncsRecurse(callp->funcp(), depth + 1, ignoreSlow);
    });
}

void Resiliator::markEvalFunctions()
{
    v3Global.rootp()->foreach([](AstCFunc* funcp) {
        const std::string& fname = funcp->name();
        if (fname == "_eval")
            markEvalFuncsRecurse(funcp, 0, /* ignoreSlow */ false);
        if (fname == "_eval_settle")
            markEvalFuncsRecurse(funcp, 0, /* ignoreSlow */ true);
    });
#if 0
    v3Global.rootp()->foreach([](AstCFunc* funcp) {
        std::cout << "Func " << funcp->name() << ": " << funcp->isEvalSubFunc() << std::endl;
    });
#endif
}

void Resiliator::emitLogLogic()
{
    emitLogLogicHeader();
    emitLogLogicSource();
    V3Stats::addStatSum("numEmittedTargets", emittedTargets.size());
}
