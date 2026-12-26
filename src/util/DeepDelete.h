#pragma once
#include <memory>
#include <new>
#include <utility>
#include <vector>

namespace chisel::util {

// Deletes the nodes of a tree one after the other. Usually, a node's destructor would delete its
// children, theirs would delete the next ones, and so on, which takes more stack than there is if
// the tree is very deep.
template <typename Node>
struct DeepDelete {
    void operator()(Node* node) const noexcept {
        thread_local std::vector<Node*> waiting;
        thread_local bool isRunning = false;
        try {
            waiting.push_back(node);
        } catch (const std::bad_alloc&) {
            delete node;
            return;
        }
        if (isRunning)
            return; // it's a child of the one being deleted below
        isRunning = true;
        while (!waiting.empty()) {
            Node* const next = waiting.back();
            waiting.pop_back();
            delete next;
        }
        isRunning = false;
    }
};

template <typename Node>
using DeepPtr = std::unique_ptr<Node, DeepDelete<Node>>;

template <typename Node, typename Value>
DeepPtr<Node> makeDeep(Value&& value) {
    return DeepPtr<Node>(new Node(std::forward<Value>(value)));
}

} // namespace chisel::util
