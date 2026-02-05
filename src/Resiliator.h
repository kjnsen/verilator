// -*- mode: C++; c-file-style: "cc-mode" -*-

#ifndef VERILATOR_RESILIATOR_H_
#define VERILATOR_RESILIATOR_H_

namespace Resiliator {

    // Maximum number of NBA targets that were logged in a single LOG_READS.
    // Set to correct value in V3EmitCFunc.h
    extern int maxEmittedTargets;

    // Called after the LOG_READS/LOG_WRITEs were emitted; uses maxEmittedTargets
    void emitLogLogic();
    void emitLogLogicHeader(); // helper
    void emitLogLogicSource(); // helper

    struct SelectorInfo {
        AstNodeDType* dtypep;
        std::vector<AstNode*> idxPtrs;
    };

    class NbaTargetsWithSelectorsVisitor : public VNVisitor {
        std::vector<std::pair<AstNode*, SelectorInfo>> m_nbaTargetsWithSelectors;

    private:
        AstNodeBiop* isIndexing(AstNode* nodep);
        AstNodeDType* trav(AstNode* nodep);
        AstNodeDType* hasNbaTargetAsChild(AstNode* nodep, SelectorInfo& info);
        void visit(AstNode* nodep) override;

    public:
        explicit NbaTargetsWithSelectorsVisitor(AstNode* nodep) {
            iterate(nodep);
        }

        std::vector<std::pair<AstNode*, SelectorInfo>>& nbaTargetsWithSelectors();
    };

} // namespace Resiliator

#endif  // Guard
