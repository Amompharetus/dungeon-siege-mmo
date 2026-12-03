// tooltipfix.h — Pure container-chain unwrapping logic for GoGui tooltip owner lookup (1.5.46).
// Kept header-only and engine-free so host unit tests can verify every nesting case directly.
#pragma once

namespace tooltipfix {

static constexpr int kMaxContainerDepth = 8;

// Walk up a Go container chain while the current node is a spellbook or backpack, stopping
// at the owning actor (or nullptr / non-container, or after kMaxContainerDepth hops to guard
// against corrupted cycles).
template <typename NodePtr, typename IsContainerFn, typename GetParentFn>
NodePtr UnwrapContainerOwner(NodePtr startParent, IsContainerFn isContainer, GetParentFn getParent) {
    NodePtr cur = startParent;
    for (int depth = 0; cur != nullptr && depth < kMaxContainerDepth; ++depth) {
        if (!isContainer(cur)) {
            break;
        }
        cur = getParent(cur);
    }
    return cur;
}

}  // namespace tooltipfix
