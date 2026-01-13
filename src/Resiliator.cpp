#include "Resiliator.h"
#include "V3EmitCFunc.h"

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
