#include "Value.h"

namespace chisel::lang {

// Down to some depth, a list frees the lists inside it as usual. Any deeper ones
// are put aside, for the outermost list to free one by one.
Value::List::~List() {
    constexpr int kMaxDepth = 32;
    thread_local int depth = 0;
    thread_local std::vector<std::vector<Value>> pending;

    if (depth == kMaxDepth) {
        // Numbers and the like need no such care.
        for (const Value& item : items)
            if (item.isVector() || item.isFunction()) {
                pending.push_back(std::move(items));
                break;
            }
        return;
    }
    ++depth;
    items.clear();
    if (depth == 1)
        while (!pending.empty()) {
            const std::vector<Value> next = std::move(pending.back());
            pending.pop_back();
        }
    --depth;
}

} // namespace chisel::lang
