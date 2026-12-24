// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): types with the names and members that the built-in formatters look for, made by
// hand. The library's own are in library.cpp and containers.cpp; a deque and a hash table of its would make a
// module larger than the fuzz targets take (docs/fuzzing.md). With library.cpp each kind of rule has a type
// here. The comments `stop:`, `shows:` and `returns:` are read by tests: guests.txt says what they mean.

// Leaves the function with the line of the first value that is not what its comment says.
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

namespace std
{

template <typename T>
struct allocator
{
};

template <typename T, typename Allocator>
struct __split_buffer_pointer_layout
{
};

template <typename T, typename Allocator, template <typename, typename> class Layout>
struct __split_buffer
{
    T* __begin_;
    T* __end_;
};

template <typename T,
          typename Pointer,
          typename Reference,
          typename MapPointer,
          typename Difference,
          Difference BlockSize>
struct __deque_iterator
{
    MapPointer __m_iter_;
    Pointer __ptr_;
};

template <typename T, typename Allocator = allocator<T>>
struct deque
{
    __split_buffer<T*, allocator<T*>, __split_buffer_pointer_layout> __map_;
    unsigned long __start_;
    unsigned long __size_;
};

template <typename T, typename Container = deque<T>>
struct stack
{
    Container c;
};

template <typename T, typename VoidPointer>
struct __forward_list_node
{
    __forward_list_node* __next_;
    T __value_;
};

template <typename T, typename Allocator = allocator<T>>
struct forward_list
{
    struct
    {
        __forward_list_node<T, void*>* __next_;
    } __before_begin_;
};

template <typename T, typename VoidPointer>
struct __hash_node
{
    __hash_node* __next_;
    unsigned long __hash_;
    T __value_;
};

template <typename Node>
struct __hash_table
{
    struct
    {
        Node* __next_;
    } __first_node_;
    unsigned long __size_;
};

template <typename Key, typename Value>
struct __hash_value_type
{
    Key first;
    Value second;
};

template <typename Key, typename Value, typename Allocator = allocator<Key>>
struct unordered_map
{
    __hash_table<__hash_node<__hash_value_type<Key, Value>, void*>> __table_;
};

template <typename T, typename Allocator = allocator<T>>
struct unordered_set
{
    __hash_table<__hash_node<T, void*>> __table_;
};

template <typename T, typename VoidPointer>
struct __tree_node
{
    __tree_node* __left_;
    __tree_node* __right_;
    __tree_node* __parent_;
    bool __is_black_;
    T __value_;
};

template <typename T, typename Allocator = allocator<T>>
struct set
{
    struct
    {
        void* __begin_node_;
        struct
        {
            __tree_node<T, void*>* __left_;
        } __end_node_;
        unsigned long __size_;
    } __tree_;
};

template <typename T>
struct optional
{
    union {
        char __null_state_;
        T __val_;
    };
    bool __engaged_;
};

template <typename T>
struct __alt
{
    T __value;
};

template <typename... Types>
union __union {
};

template <typename First, typename... Rest>
union __union<First, Rest...> {
    __alt<First> __head;
    __union<Rest...> __tail;
};

template <typename... Types>
struct variant
{
    struct
    {
        __union<Types...> __data;
        unsigned char __index;
    } __impl_;
};

template <typename First, typename Second>
struct pair
{
    First first;
    Second second;
};

} // namespace std

// What is behind the variables. It has no debug information: a client would show it among them.
#define HIDDEN __attribute__((nodebug)) static

// Two blocks of a deque, of 512 bytes each.
HIDDEN int blocks[2][128] = { {}, { 2, 3 } };
HIDDEN int* blockPointers[] = { blocks[0], blocks[1] };
using ListNode = std::__forward_list_node<int, void*>;
HIDDEN ListNode listNodes[] = { { &listNodes[1], 5 }, { nullptr, 6 } };
using MapNode = std::__hash_node<std::__hash_value_type<int, int>, void*>;
HIDDEN MapNode mapNodes[] = { { &mapNodes[1], 1, { 1, 10 } }, { nullptr, 2, { 2, 20 } } };
using HashedNode = std::__hash_node<int, void*>;
HIDDEN HashedNode hashedNodes[] = { { &hashedNodes[1], 4, 4 }, { nullptr, 7, 7 } };
using TreeNode = std::__tree_node<int, void*>;
HIDDEN TreeNode treeNodes[] = { { &treeNodes[1], &treeNodes[2], nullptr, true, 2 },
                                { nullptr, nullptr, &treeNodes[0], false, 1 },
                                { nullptr, nullptr, &treeNodes[0], false, 3 } };

// shows: inBlocks = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::deque<int> inBlocks { { &blockPointers[0], &blockPointers[2] }, 127, 3 };
// shows: stacked = size 2 { [0] = 2, [1] = 3 }
std::stack<int> stacked { { { &blockPointers[0], &blockPointers[2] }, 128, 2 } };
// shows: linked = size 2 { [0] = 5, [1] = 6 }
std::forward_list<int> linked { { &listNodes[0] } };
// shows: byKey = size 2 { [1] = 10, [2] = 20 }
std::unordered_map<int, int> byKey { { { &mapNodes[0] }, 2 } };
// shows: hashed = size 2 { [0] = 4, [1] = 7 }
std::unordered_set<int> hashed { { { &hashedNodes[0] }, 2 } };
// shows: ordered = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::set<int> ordered { { nullptr, { &treeNodes[0] }, 3 } };
// shows: maybe = 8
std::optional<int> maybe { { .__val_ = 8 }, true };
// shows: either = 9
std::variant<char, int> either { { { .__tail = { .__head = { 9 } } }, 1 } };
// shows: both = (3, 4)
std::pair<int, int> both { 3, 4 };
// The formatter of a deque asks for this type, by which it knows the version of the library.
std::__deque_iterator<int, int*, int&, int**, long, 0> iterator { nullptr, nullptr };

int sumOfBlocks(std::deque<int> const& values)
{
    int sum = 0;
    unsigned long index = 0;
    while (index < values.__size_)
    {
        unsigned long const place = values.__start_ + index;
        sum += values.__map_.__begin_[place / 128][place % 128];
        ++index;
    }
    return sum;
}

template <typename Node>
int countOf(Node const* node)
{
    int count = 0;
    while (node != nullptr)
    {
        node = node->__next_;
        ++count;
    }
    return count;
}

int sumOfTree(TreeNode const* node)
{
    if (node == nullptr)
        return 0;
    int const left = sumOfTree(node->__left_);
    int const right = sumOfTree(node->__right_);
    return left + node->__value_ + right;
}

/// returns: 12
extern "C" __attribute__((export_name("run"))) int run()
{
    // The parent of the first node is the end of the tree, whose type is another one.
    blocks[0][127] = 1;
    treeNodes[0].__parent_ = reinterpret_cast<TreeNode*>(&ordered.__tree_.__end_node_);
    EXPECT(sumOfBlocks(inBlocks) == 6); // stop: filled
    EXPECT(sumOfBlocks(stacked.c) == 5);
    EXPECT(countOf(linked.__before_begin_.__next_) == 2);
    EXPECT(countOf(byKey.__table_.__first_node_.__next_) == 2);
    EXPECT(countOf(hashed.__table_.__first_node_.__next_) == 2);
    EXPECT(sumOfTree(ordered.__tree_.__end_node_.__left_) == 6);
    EXPECT(maybe.__engaged_ && maybe.__val_ == 8);
    EXPECT(either.__impl_.__index == 1 && either.__impl_.__data.__tail.__head.__value == 9);
    EXPECT(both.first + both.second == 7 && iterator.__ptr_ == nullptr);
    return 12;
}
