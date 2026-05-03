// -*- mode: C++; c-file-style: "cc-mode" -*-

#ifndef VERILATOR_RESILIATOR_H_
#define VERILATOR_RESILIATOR_H_

#include "V3File.h"

namespace Resiliator {

    // Maximum number of NBA targets that were logged in a single LOG_READS.
    // Set to correct value in V3EmitCFunc.h
    extern int maxEmittedTargets;

    // Number of Flip-flops that are targets for the FI campaign
    extern int numFlops;

    // Called after the LOG_READS/LOG_WRITEs were emitted; uses maxEmittedTargets
    void emitLogLogic();
    // Helpers
    void emitLogLogicHeader();
    void emitLogLogicSource();

    struct HashOfps {
        V3OutCFile* h;       // resiliator_hash.h
        V3OutCFile* cpp;     // resiliator_hash.cpp
        V3OutCFile* init;    // resiliator_hash_init.cpp
        V3OutCFile* arrs;    // resiliator_hash_arrays.cpp
        V3OutCFile* tmap;    // resiliator_hash_targetmap.cpp
        std::ofstream* keys; // resiliator_hash_keys.bin
    };

    void emitHashLogic();
    // Helpers
    uint64_t randUniqueU64();
    std::string emitBasicHashLine(
        const std::string& varNameProtected, const std::string& suffix,
        std::vector<std::pair<std::string, int>> dimensions, HashOfps& ofps,
        bool isResiliatorTarget);
    std::string emitVarHashRecurse(
        const AstVar* varp, const std::string& varNameProtected,
        AstNodeDType* dtypep, int depth, const std::string& suffix,
        std::vector<std::pair<std::string, int>> dimensions, HashOfps& ofps);

    // Code that can hash NBA targets from contiguous memory
    void emitContMemHashLogic(
        std::unordered_map<AstNodeModule*, std::vector<AstVar*>> sortedVars);

    struct FlopOfps {
        V3OutCFile* h;   // resiliator_flops.h
        V3OutCFile* cpp; // resiliator_flops.cpp
        V3OutCFile* map; // resiliator_log_map.cpp
    };

    void emitFFRecurse(const AstVar* varp, const std::string& curStr,
                      AstNodeDType* dtypep, int& numFlops, FlopOfps& ofps);
    void emitFlops();

    struct NamesAndDiffOfps {
        V3OutCFile* names_h;   // resiliator_names.h
        V3OutCFile* names_cpp; // resiliator_names.cpp
        V3OutCFile* diff_h;    // resiliator_diff.cpp
        V3OutCFile* diff_cpp;  // resiliator_diff.cpp
    };

    std::string protectRawStr(std::string str);
    void emitNamesAndDiffRecurse(
        const AstVar* varp, std::string varNameProtected,
        AstNodeDType* dtypep, int depth, std::string prettyNameExpr,
        NamesAndDiffOfps& ofps);
    void emitNamesAndDiff();

    void markEvalFunctions();
    void markEvalFuncsRecurse(AstCFunc* nodep, int depth, bool ignoreSlow);

    struct SelectorInfo {
        AstNodeDType* dtypep;
        std::vector<AstNode*> idxPtrs;
    };

    AstNodeBiop* isIndexing(AstNode* nodep);

    class TargetsWithSelectorsVisitor : public VNVisitor {
        std::vector<std::pair<AstNode*, SelectorInfo>> m_targetsWithSelectors;

    private:
        AstNodeDType* trav(AstNode* nodep);
        AstNodeDType* hasTargetAsChild(AstNode* nodep, SelectorInfo& info);
        void visit(AstNode* nodep) override;

    public:
        explicit TargetsWithSelectorsVisitor(AstNode* nodep) {
            iterate(nodep);
        }

        std::vector<std::pair<AstNode*, SelectorInfo>>& targetsWithSelectors();
    };

} // namespace Resiliator

#endif  // Guard
