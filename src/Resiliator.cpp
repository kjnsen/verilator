// -*- mode: C++; c-file-style: "cc-mode" -*-

#include "Resiliator.h"
#include "V3EmitCBase.h"
#include "V3Os.h"
#include <random>

int Resiliator::maxEmittedTargets = 0;
int Resiliator::numFlops = 0;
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

    ofp->puts("\n#define NUM_FLOPS " + cvtToStr(numFlops) + "\n");

    ofp->putsNoTracking(
R"(
enum class EvalPhase
{
    Sequent,
    Comb,
    Idle,
};

extern EvalPhase g_eval_phase;
extern uint32_t g_cycle_log;
extern bool g_eval_posedge;

enum class Access {
    None,
    Read,
    Write,
};

struct TargetInfo {
    int first_idx; // Index for flops vector that belongs to bit 0 of this target
    int nbits; // Number of bits this target has
};

// One logged eval logs for 2 cycles at most. Need third to retrieve old state.
// Four so that modulo can be compiled into an AND: x & 0x3.
#define NUM_TRACKED_CYCS 4

class RotatingAccessBuffer {
private:
    std::array<std::array<Access, NUM_FLOPS>, NUM_TRACKED_CYCS> m_accesses;

public:
    inline std::array<Access, NUM_FLOPS>& operator[](size_t cycle) {
        return m_accesses[cycle % NUM_TRACKED_CYCS];
    }
};

extern RotatingAccessBuffer g_accesses;

extern std::unordered_map<void *, TargetInfo> g_log_map;

void init_log_map()" + EmitCUtil::symClassName() + R"(* s);

void handle_read(int ff_idx);

template <typename T>
T log_reads_impl(std::function<T()> expr_func, std::initializer_list<void *> addrs)
{
    auto real_return = expr_func();

    for (int i = 0; i < addrs.size(); ++i) {
        TargetInfo& info = g_log_map[*(addrs.begin() + i)];

        for (int bit_index = 0; bit_index < info.nbits; ++bit_index) {
            uint8_t *addr = static_cast<uint8_t *>(*(addrs.begin() + i));
            int byte_offset = bit_index / 8;
            int bit_offset = bit_index % 8;

            // Flip the bit, evaluate expr, undo flip
            addr[byte_offset] ^= 1 << bit_offset;
            auto res = expr_func();
            addr[byte_offset] ^= 1 << bit_offset;

            // Check if it had an effect
            if (res != real_return)
                handle_read(info.first_idx + bit_index);
        }
    }

    return real_return;
}

template <typename T>
auto log_reads(T expr_lambda, std::initializer_list<void *> addrs)
{
    using RetType = decltype(expr_lambda());

    return log_reads_impl<RetType>(std::function<RetType()>(expr_lambda), addrs);
}

void log_write_impl(uint32_t *addr);
void log_write_offset_impl(uint32_t *addr, int offset, int numbits);

template <typename T>
T& log_write(T& sigref)
{
    log_write_impl((uint32_t*)&sigref);
    return sigref;
}

template <typename T>
T* log_write(T* sigref)
{
    log_write_impl((uint32_t*)sigref);
    return sigref;
}

template <typename T>
T& log_write_offset(T& sigref, int offset, int numbits)
{
    log_write_offset_impl((uint32_t*)&sigref, offset, numbits);
    return sigref;
}

template <typename T>
T* log_write_offset(T* sigref, int offset, int numbits)
{
    log_write_offset_impl((uint32_t*)sigref, offset, numbits);
    return sigref;
}

#define EXPR_LAMBDA(expr) ([&](){return expr;})

// FOREACH macro helpers for logging of reads
#define FE_0(expr) expr
#define FE_1(expr, sig) log_reads(EXPR_LAMBDA(expr), {&sig})
)"
    );

    // Output FOREACH helper macros similar to FE_1
    for (int i = 2; i <= maxEmittedTargets; ++i) {
        std::string params = "";
        std::string addrs = "";

        for (int j = 0; j < i; ++j) {
            std::string num = cvtToStr(j);

            params += ",s" + num;
            addrs += "&s" + num + ",";
        }
        ofp->putsNoTracking(
            "#define FE_" + cvtToStr(i) + "(expr" + params + ") "
            "log_reads(EXPR_LAMBDA(expr), {" + addrs + "})\n"
        );
    }

    ofp->putsNoTracking(
        "\n"
        "#define GET_MACRO(s0"
    );

    // Output GET_MACRO content, which counts the arguments.
    // Counters have the form: ",s<i>"
    for (int i = 1; i <= maxEmittedTargets; ++i) {
        ofp->putsNoTracking(",s" + cvtToStr(i));
    }

    ofp->putsNoTracking(
        ",name,...) name \n"
        "#define FOR_EACH(expr, ...) \\\n"
        "    GET_MACRO(_0,##__VA_ARGS__,"
    );

    // Output content from the GET_MACRO call, with the form: "FE_<i>,"
    for (int i = maxEmittedTargets; i >= 0; --i) {
        ofp->putsNoTracking("FE_" + cvtToStr(i) + ",");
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

RotatingAccessBuffer g_accesses;

void add(int ff_idx, int cycle, Access acc)
{
    int cyc_idx = cycle % NUM_TRACKED_CYCS;
    if (g_accesses[cyc_idx][ff_idx] == Access::None) {
        g_accesses[cyc_idx][ff_idx] = acc;
    }
}

void handle_read(int ff_idx)
{
    uint32_t cycle = g_cycle_log;
    if (!g_eval_posedge && g_eval_phase == EvalPhase::Comb)
        ++cycle;

    add(ff_idx, cycle, Access::Read);
}

void log_write_offset_impl(uint32_t *addr, int offset, int numbits)
{
    assert(g_eval_phase != EvalPhase::Comb &&
           "Written to FF in combinatorial eval phase!\n");

    TargetInfo& info = g_log_map[(void *)addr];
    int start = info.first_idx + offset;
    int end = start + numbits;
    for (int i = start; i < end; ++i) {
        add(i, g_cycle_log, Access::Write);
    }
}

void log_write_impl(uint32_t *addr)
{
    assert(g_eval_phase != EvalPhase::Comb &&
           "Written to FF in combinatorial eval phase!\n");

    TargetInfo& info = g_log_map[(void *)addr];
    for (int i = 0; i < info.nbits; ++i) {
        add(info.first_idx + i, g_cycle_log, Access::Write);
    }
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

// Dimensions: pair of iteration variable names and dimensions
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
            const int numElements = dtypep->widthWords();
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
    ofps.h->putsGuard();
    ofps.cpp->putsHeader();
    ofps.init->putsHeader();
    ofps.arrs->putsHeader();
    ofps.tmap->putsHeader();

    ofps.h->puts("\nuint64_t hash_state(const " + EmitCUtil::topClassName() + "* top);\n\n");
    ofps.h->puts("extern std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;\n\n");
    ofps.h->puts("void init_hash_keys();\n");
    ofps.h->puts("void init_ff_key_map(const " + EmitCUtil::topClassName() + "* top);\n\n");
    ofps.h->puts("struct HashBlock {\n");
    ofps.h->puts("uint8_t *start;\n");
    ofps.h->puts("size_t size;\n\n");
    ofps.h->puts("HashBlock(uint8_t* s, size_t sz) : start(s), size(sz) {}\n");
    ofps.h->puts("};\n\n");
#if 0
    ofps.h->puts("uint64_t XX3_64bits(const void *, size_t);\n\n");
    ofps.h->puts("inline uint64_t hash_cont_mem(const std::vector<HashBlock>& blocks) {\n");
    ofps.h->puts("uint64_t hash = 0;\n");
    ofps.h->puts("for (const HashBlock& block : blocks) {\n");
    ofps.h->puts("hash ^= XX3_64bits(block.start, block.size);\n");
    ofps.h->puts("}\n");
    ofps.h->puts("return hash;\n");
    ofps.h->puts("}\n\n");
#endif
    ofps.h->puts("std::vector<HashBlock> register_hash_blocks(" + EmitCUtil::symClassName() + "* s);\n\n");

    ofps.cpp->puts("#include \"resiliator_hash.h\"\n\n");
    ofps.cpp->puts("uint64_t hash_state(const " + EmitCUtil::topClassName() + "* top) {\n");
    ofps.cpp->puts("uint64_t hash = 0;\n");
    ofps.cpp->puts(EmitCUtil::symClassName() + "* symsp = top->rootp->vlSymsp;\n");

    ofps.init->puts("#include \"resiliator_hash.h\"\n");
    ofps.init->puts("#include <fstream>\n");
    ofps.init->puts("#include <stdexcept>\n\n");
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

    ofps.h->putsEndGuard();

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

void Resiliator::emitFFRecurse(
    const AstVar* varp, const std::string& curStr,
    AstNodeDType* dtypep, int& numFlops, FlopOfps& ofps)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        for (int i = 0; i < adtypep->elementsConst(); ++i) {
            emitFFRecurse(varp, curStr + "[" + cvtToStr(i) + "]",
                                       adtypep->subDTypep(), numFlops, ofps);
        }
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            emitFFRecurse(varp, curStr + "." + itemp->nameProtect(),
                                       itemp->dtypep(), numFlops, ofps);
        }
    } else if (basicp &&
                (basicp->keyword() == VBasicDTypeKwd::STRING ||
                 basicp->isForkSync() ||
                 basicp->isProcessRef() ||
                 basicp->isDelayScheduler() ||
                 basicp->isTriggerScheduler() ||
                 basicp->isDynamicTriggerScheduler() ||
                 basicp->isRandomGenerator() ||
                 basicp->isStdRandomGenerator())) {
    } else if (basicp) {
        int numBits = dtypep->widthMin();
        if (dtypep->isWide()) {
            int word = 0;
            int bit = 0;
            while (bit < numBits) {
                ofps.cpp->puts("/* " + cvtToStr(numFlops + bit) + " */ ");
                ofps.cpp->puts("FlipFlop(&" + curStr);
                ofps.cpp->puts("[" + cvtToStr(word) + "]");
                ofps.cpp->puts("," + cvtToStr(bit) + "),\n");
                if (bit < 31) {
                    ++bit;
                } else {
                    bit = 0;
                    numBits -= 32;
                    ++word;
                    ofps.map->puts("g_log_map[&" + curStr + "[" + cvtToStr(word) + "]] = {");
                    ofps.map->puts(cvtToStr(numFlops) + ", 32};\n");
                    numFlops += 32;
                }
            }
            if (bit > 0) {
                ofps.map->puts("g_log_map[&" + curStr + "[" + cvtToStr(word) + "]] = {");
                ofps.map->puts(cvtToStr(numFlops) + ", " + cvtToStr(bit) + "};\n");
                numFlops += bit;
            }
        } else {
            for (int i = 0; i < numBits; ++i) {
                ofps.cpp->puts("/* " + cvtToStr(numFlops + i) + " */ ");
                ofps.cpp->puts("FlipFlop(&" + curStr);
                ofps.cpp->puts("," + cvtToStr(i) + "),\n");
            }
            ofps.map->puts("g_log_map[&" + curStr + "] = {");
            ofps.map->puts(cvtToStr(numFlops) + ", " + cvtToStr(numBits) + "};\n");
            numFlops += numBits;
        }
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in FlipFlop generator: " << varp->prettyTypeName());
    }
}

void Resiliator::emitFlops()
{
    FlopOfps ofps;

    // Create resiliator_flops.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_flops.h";
    ofps.h = new V3OutCFile(filename);

    // Create and register resiliator_flops.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_flops.cpp";
    ofps.cpp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_log_map.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_log_map.cpp";
    ofps.map = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofps.h->putsHeader();
    ofps.h->putsGuard();

    ofps.h->putsNoTracking(
R"(
extern std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;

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

    uint64_t unflip_for_hash_old(uint64_t hash) {
      uint64_t unflipped_val = *addr ^ (1ULL << this->bit_index);
      return hash + (unflipped_val - *addr) * g_ff_key_map[addr];
    }

    int get() {
      return !!(*addr & (1ULL << this->bit_index));
    }
};

std::vector<FlipFlop> get_flops()" + EmitCUtil::symClassName() + " *s);\n");

    ofps.cpp->putsHeader();
    ofps.cpp->puts("\n#include \"resiliator_flops.h\"\n\n");
    ofps.cpp->puts("std::vector<FlipFlop> get_flops(" + EmitCUtil::symClassName() + " *s)\n");
    ofps.cpp->puts("{\n");
    ofps.cpp->puts("std::vector<FlipFlop> flops = {\n");

    ofps.map->puts("#include \"resiliator_log.h\"\n\n");
    ofps.map->puts("std::unordered_map<void *, TargetInfo> g_log_map;\n\n");
    ofps.map->puts("void init_log_map(" + EmitCUtil::symClassName() + "* s) {\n");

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

            emitFFRecurse(varp, varNameProtect, varp->dtypep(), numFlops, ofps);
        });
    });

    ofps.h->putsEndGuard();

    ofps.cpp->puts("};\n");
    ofps.cpp->puts("return flops;\n");
    ofps.cpp->puts("}\n");

    ofps.map->puts("}\n");

    delete ofps.h;
    delete ofps.cpp;
    delete ofps.map;
}

// Protect a string that is going to be put into R"(...)"
// If it contains ')"', replace it with ')" ")\"" R"('
std::string Resiliator::protectRawStr(std::string str)
{
    size_t pos = 0;

    while ((pos = str.find(")\"", pos)) != std::string::npos) {
        constexpr const char *replacement = ")\" \")\\\"\" R\"(";
        str.replace(pos, 2, replacement);
        pos += strlen(replacement);
    }

    return str;
}

void Resiliator::emitNamesAndDiffRecurse(
    const AstVar* varp, std::string varNameProtected,
    AstNodeDType* dtypep, int depth, std::string prettyNameExpr,
    NamesAndDiffOfps& ofps)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        const std::string ivar = "__Vi"s + cvtToStr(depth);
        const int numElements = adtypep->elementsConst();
        const std::string for_loop_header =
            "for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
            + cvtToStr(numElements) + "; ++" + ivar + ") {\n";
        ofps.names_cpp->puts(for_loop_header);
        ofps.diff_cpp->puts(for_loop_header);
        varNameProtected += "[" + ivar + "]";
        prettyNameExpr += "[)\" + std::to_string(" + ivar + ") + R\"(]";
        emitNamesAndDiffRecurse(varp, varNameProtected, adtypep->subDTypep(),
                                depth + 1, prettyNameExpr, ofps);
        ofps.names_cpp->puts("}\n");
        ofps.diff_cpp->puts("}\n");
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            emitNamesAndDiffRecurse(
                varp, varNameProtected + "." + itemp->nameProtect(),
                itemp->dtypep(), depth + 1, prettyNameExpr + "."
                + protectRawStr(itemp->prettyName()),
                ofps);
        }
    } else if (basicp &&
                (basicp->keyword() == VBasicDTypeKwd::STRING ||
                 basicp->isForkSync() ||
                 basicp->isProcessRef() ||
                 basicp->isDelayScheduler() ||
                 basicp->isTriggerScheduler() ||
                 basicp->isDynamicTriggerScheduler() ||
                 basicp->isRandomGenerator() ||
                 basicp->isStdRandomGenerator())) {
        // Ignore
    } else if (basicp) {
        if (dtypep->isWide()) {
            const std::string ivar = "__Vi"s + cvtToStr(depth);
            const int numElements = dtypep->widthWords();
            const std::string for_loop_header =
                "for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
                + cvtToStr(numElements) + "; ++" + ivar + ") {\n";
            ofps.names_cpp->puts(for_loop_header);
            ofps.diff_cpp->puts(for_loop_header);
            varNameProtected += "[" + ivar + "]";
            prettyNameExpr += "[)\" + std::to_string(" + ivar + ") + R\"(]";

            ofps.names_cpp->puts("g_names_map[&s->" + varNameProtected + "] = ");
            ofps.names_cpp->putsNoTracking(prettyNameExpr + ")\"");
            ofps.names_cpp->puts(";\n}\n");
            ofps.diff_cpp->puts("CHECK_DIFF_AND_ADD(" + varNameProtected + ");\n");
            ofps.diff_cpp->puts("}\n");
        } else {
            ofps.names_cpp->puts("g_names_map[&s->" + varNameProtected + "] = ");
            ofps.names_cpp->putsNoTracking(prettyNameExpr + ")\"");
            ofps.names_cpp->puts(";\n");
            ofps.diff_cpp->puts("CHECK_DIFF_AND_ADD(" + varNameProtected + ");\n");
        }
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in name and diff functions generator: " << varp->prettyTypeName());
    }
}

void Resiliator::emitNamesAndDiff()
{
    NamesAndDiffOfps ofps;

    // Create resiliator_flops.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_diff.h";
    ofps.diff_h = new V3OutCFile(filename);

    // Create and register resiliator_flops.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_diff.cpp";
    ofps.diff_cpp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create resiliator_names.h
    filename = v3Global.opt.makeDir() + "/resiliator_names.h";
    ofps.names_h = new V3OutCFile(filename);

    // Create and register resiliator_names.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_names.cpp";
    ofps.names_cpp = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofps.names_h->putsHeader();
    ofps.names_cpp->putsHeader();
    ofps.diff_h->putsHeader();
    ofps.diff_cpp->putsHeader();

    ofps.names_h->putsGuard();
    ofps.diff_h->putsGuard();

    ofps.names_h->puts("\nextern std::unordered_map<void *, std::string> g_names_map;\n\n");
    ofps.names_h->puts("void init_names_map(" + EmitCUtil::symClassName() + "* s);\n");

    ofps.names_cpp->puts("#include \"resiliator_names.h\"\n\n");
    ofps.names_cpp->puts("std::unordered_map<void *, std::string> g_names_map;\n\n");
    ofps.names_cpp->puts("void init_names_map(" + EmitCUtil::symClassName() + "* s) {\n");

    ofps.diff_h->puts("\nstruct DiffInfo {\n");
    ofps.diff_h->puts("void *addr_golden;\n");
    ofps.diff_h->puts("void *addr_faulty;\n");
    ofps.diff_h->puts("size_t size;\n\n");
    ofps.diff_h->puts("DiffInfo(void *g, void *f, size_t sz)\n");
    ofps.diff_h->puts("      : addr_golden(g)\n");
    ofps.diff_h->puts("    , addr_faulty(f)\n");
    ofps.diff_h->puts("    , size(sz) {}\n");
    ofps.diff_h->puts("};\n\n");
    ofps.diff_h->puts("std::vector<DiffInfo> state_diff(");
    ofps.diff_h->puts(EmitCUtil::symClassName() + "* golden, ");
    ofps.diff_h->puts(EmitCUtil::symClassName() + "* faulty);\n");

    ofps.diff_cpp->puts("#include \"resiliator_diff.h\"\n\n");
    ofps.diff_cpp->puts("#define CHECK_DIFF_AND_ADD(sig) \\\n");
    ofps.diff_cpp->puts("if (golden->sig != faulty->sig) { \\\n");
    ofps.diff_cpp->puts("res.emplace_back(&golden->sig, &faulty->sig, sizeof(golden->sig)); \\\n");
    ofps.diff_cpp->puts("}\n\n");
    ofps.diff_cpp->puts("std::vector<DiffInfo> state_diff(");
    ofps.diff_cpp->puts(EmitCUtil::symClassName() + "* golden, ");
    ofps.diff_cpp->puts(EmitCUtil::symClassName() + "* faulty) {\n");
    ofps.diff_cpp->puts("std::vector<DiffInfo> res;\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        modp->foreach([&](AstVar* varp) {
            if (!varp->isNbaTarget())
                return;

            std::string varNameProtected =
                VIdProtect::protectIf(scopep->nameDotless(), scopep->protect()) + 
                "." + varp->nameProtect();

            std::string varNamePretty;
            if (scopep->prettyName() != "TOP") {
                varNamePretty = scopep->prettyName() + ".";
            }
            varNamePretty += varp->prettyName();

            emitNamesAndDiffRecurse(
                varp, varNameProtected, varp->dtypep(), 0,
                "R\"(" + protectRawStr(varNamePretty), ofps);
        });
    });

    ofps.names_h->putsEndGuard();
    ofps.diff_h->putsEndGuard();

    ofps.names_cpp->puts("}\n");
    ofps.diff_cpp->puts("return res;\n");
    ofps.diff_cpp->puts("}\n");

    delete ofps.names_h;
    delete ofps.names_cpp;
    delete ofps.diff_h;
    delete ofps.diff_cpp;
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
        return;
    }

    nodep->isEvalSubFunc(true);
    nodep->foreach([&](AstNodeCCall* callp) {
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
}

void Resiliator::emitContMemHashLogic(
    std::unordered_map<AstNodeModule*, std::vector<AstVar*>> sortedVars)
{
    // Create and register resiliator_hash_cont.cpp
    std::string filename = v3Global.opt.makeDir() + "/resiliator_hash_cont.cpp";
    V3OutCFile* ofp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofp->putsHeader();

    ofp->puts("\n#include \"resiliator_hash.h\"\n\n");
#if 0
    ofp->puts("uint64_t XX3_64bits(const void *, size_t);\n\n");

    ofp->puts("inline uint64_t hash_cont_mem(const std::vector<HashBlock>& blocks) {\n");
    ofp->puts("uint64_t hash = 0;\n");
    ofp->puts("for (const HashBlock& block : blocks) {\n");
    ofp->puts("hash ^= XX3_64bits(block.start, block.size);\n");
    ofp->puts("}\n");
    ofp->puts("return hash;\n");
    ofp->puts("}\n\n");
#endif

    ofp->puts("std::vector<HashBlock> register_hash_blocks(" +
              EmitCUtil::symClassName() + "* s) {\n");
    ofp->puts("std::vector<HashBlock> blocks{};\n");
    ofp->puts("uint8_t *cur_start;\n");
    ofp->puts("uint8_t *cur_end;\n");
    ofp->puts("size_t cur_size;\n\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        std::vector<AstVar*>& varps = sortedVars[modp];

        std::string startVarNameProtect;
        std::string lastVarNameProtect;

        for (AstVar* varp : varps) {
            if (!varp->isNbaTarget()) {
                break;
            }

            std::string curVarNameProtect = "s->" +
                VIdProtect::protectIf(scopep->nameDotless(), scopep->protect()) +
                "." + varp->nameProtect();

            if (startVarNameProtect.empty()) {
                startVarNameProtect = curVarNameProtect;
            }
            lastVarNameProtect = curVarNameProtect;
        }

        if (!startVarNameProtect.empty()) {
            ofp->puts("// " + EmitCUtil::prefixNameProtect(modp) + "\n");
            ofp->puts("cur_start = reinterpret_cast<uint8_t*>(&" + startVarNameProtect + ");\n");
            ofp->puts("cur_end = reinterpret_cast<uint8_t*>(&" + lastVarNameProtect + ");\n");
            ofp->puts("cur_size = static_cast<size_t>(cur_end - cur_start) + sizeof(" +
                      lastVarNameProtect + ");\n");
            ofp->puts("blocks.emplace_back(cur_start, cur_size);\n");
        }
    });

    ofp->puts("\nfor (HashBlock& block : blocks) {\n");
    ofp->puts("std::memset(block.start, 0, block.size);\n");
    ofp->puts("}\n\n");
    ofp->puts("return blocks;\n");
    ofp->puts("}\n");

    delete ofp;
}

void Resiliator::emitLogLogic()
{
    emitLogLogicHeader();
    emitLogLogicSource();
    V3Stats::addStatSum("numEmittedTargets", emittedTargets.size());
}
