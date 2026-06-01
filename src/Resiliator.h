// -*- mode: C++; c-file-style: "cc-mode" -*-

#ifndef VERILATOR_RESILIATOR_H_
#define VERILATOR_RESILIATOR_H_

#include "V3Ast.h"
#include "V3File.h"

namespace Resiliator {

    // Maximum number of NBA targets that were logged in a single LOG_READS.
    // Set to correct value in V3EmitCFunc.h
    extern std::atomic<int> maxEmittedTargets;

    // Number of Flip-flops that are targets for the FI campaign
    extern int numFlops;

    // Called after the LOG_READS/LOG_WRITEs were emitted; uses maxEmittedTargets
    void emitLogLogic();
    // Helpers
    void emitLogLogicHeader();
    void emitLogLogicSource();

    // Code that can hash NBA targets from contiguous memory
    void emitHashLogic(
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

    AstNodeBiop* isIndexing(AstNode* nodep);

    class TargetsVisitor : public VNVisitor {
        std::vector<AstNode*> m_targets;

    private:
        bool hasTargetAsChild(AstNode* nodep);
        void visit(AstNode* nodep) override;

    public:
        explicit TargetsVisitor(AstNode* nodep) {
            iterate(nodep);
        }

        std::vector<AstNode*>& targets();
    };

} // namespace Resiliator

#endif  // Guard
