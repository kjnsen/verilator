// -*- mode: C++; c-file-style: "cc-mode" -*-
//*************************************************************************
// DESCRIPTION: Verilator: Pre C-Emit stage changes
//
// Code available from: https://verilator.org
//
//*************************************************************************
//
// Copyright 2003-2025 by Wilson Snyder. This program is free software; you
// can redistribute it and/or modify it under the terms of either the GNU
// Lesser General Public License Version 3 or the Perl Artistic License
// Version 2.0.
// SPDX-License-Identifier: LGPL-3.0-only OR Artistic-2.0
//
//*************************************************************************

#ifndef VERILATOR_RESILIATOR_H_
#define VERILATOR_RESILIATOR_H_

class EmitCFunc;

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
        EmitCFunc* m_outerp;

    private:
        AstNodeBiop* isIndexing(AstNode* nodep);
        AstNodeDType* trav(AstNode* nodep);
        AstNodeDType* hasNbaTargetAsChild(AstNode* nodep, SelectorInfo& info);
        void visit(AstNode* nodep) override;

    public:
        explicit NbaTargetsWithSelectorsVisitor(AstNode* nodep, EmitCFunc* outerp) : m_outerp(outerp) {
            iterate(nodep);
        }

        std::vector<std::pair<AstNode*, SelectorInfo>>& nbaTargetsWithSelectors();
    };

} // namespace Resiliator

#endif  // Guard
