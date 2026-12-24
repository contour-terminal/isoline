// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): every type of the standard library that Isoline has a built-in formatter for,
// each as globals and as locals, filled and empty, and vector<bool>, which keeps its raw view. The comments
// `stop:`, `shows:` and `returns:` are read by tests: guests.txt says what they mean.
#include <array>
#include <cstdint>
#include <deque>
#include <expected>
#include <forward_list>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <span>
#include <stack>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

// Leaves the function with the line of the first value that is not what its comment says.
#define EXPECT(condition)     \
    do                        \
    {                         \
        if (!(condition))     \
            return -__LINE__; \
    } while (0)

namespace
{

/// A deque whose first element lies in another block than the others: push_front() starts a new block.
std::deque<int> inTwoBlocks(int first, int second, int third)
{
    std::deque<int> values { second, third };
    values.push_front(first);
    return values;
}

/// A type the library does not know, inside of its containers.
struct Item
{
    int id;
    std::optional<std::string> name;
};

} // namespace

// shows: globalShortString = "hello"
std::string globalShortString = "hello";
// shows: emptyGlobalString = ""
std::string emptyGlobalString;
// shows: globalLongString = "a text too long to lie in the string itself"
std::string globalLongString = "a text too long to lie in the string itself";
// shows: globalStringView = "a view of a text"
std::string_view globalStringView = "a view of a text";
// shows: emptyGlobalStringView = ""
std::string_view emptyGlobalStringView;
// shows: globalVector = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::vector<int> globalVector { 1, 2, 3 };
// shows: emptyGlobalVector = size 0
std::vector<int> emptyGlobalVector;
// shows: globalStrings = size 2 { [0] = "a", [1] = "bc" }
std::vector<std::string> globalStrings { "a", "bc" };
std::vector<bool> globalBits { true, false, true };
std::vector<bool> emptyGlobalBits;
// shows: globalArray = size 3 { [0] = 4, [1] = 5, [2] = 6 }
std::array<int, 3> globalArray { 4, 5, 6 };
// shows: emptyGlobalArray = size 0
std::array<int, 0> emptyGlobalArray;
// shows: globalSpan = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::span<int> globalSpan { globalVector };
// shows: emptyGlobalSpan = size 0
std::span<int> emptyGlobalSpan;
// shows: globalFixedSpan = size 3 { [0] = 4, [1] = 5, [2] = 6 }
std::span<int, 3> globalFixedSpan { globalArray };
// shows: globalDeque = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::deque<int> globalDeque = inTwoBlocks(1, 2, 3);
// shows: emptyGlobalDeque = size 0
std::deque<int> emptyGlobalDeque;
// shows: globalList = size 2 { [0] = 1, [1] = 2 }
std::list<int> globalList { 1, 2 };
// shows: emptyGlobalList = size 0
std::list<int> emptyGlobalList;
// shows: globalForwardList = size 2 { [0] = 5, [1] = 6 }
std::forward_list<int> globalForwardList { 5, 6 };
// shows: emptyGlobalForwardList = size 0
std::forward_list<int> emptyGlobalForwardList;
// shows: globalMap = size 3 { [1] = "a", [2] = "b", [3] = "c" }
std::map<int, std::string> globalMap { { 2, "b" }, { 1, "a" }, { 3, "c" } };
// shows: emptyGlobalMap = size 0
std::map<int, std::string> emptyGlobalMap;
// shows: globalMultiMap = size 3 { [1] = 10, [1] = 11, [2] = 20 }
std::multimap<int, int> globalMultiMap { { 1, 10 }, { 2, 20 }, { 1, 11 } };
// shows: emptyGlobalMultiMap = size 0
std::multimap<int, int> emptyGlobalMultiMap;
// shows: globalSet = size 3 { [0] = 1, [1] = 2, [2] = 3 }
std::set<int> globalSet { 3, 1, 2 };
// shows: emptyGlobalSet = size 0
std::set<int> emptyGlobalSet;
// shows: globalMultiSet = size 3 { [0] = 1, [1] = 2, [2] = 2 }
std::multiset<int> globalMultiSet { 2, 1, 2 };
// shows: emptyGlobalMultiSet = size 0
std::multiset<int> emptyGlobalMultiSet;
// shows: globalUnorderedMap = size 1 { ["one"] = 1 }
std::unordered_map<std::string, int> globalUnorderedMap { { "one", 1 } };
// shows: emptyGlobalUnorderedMap = size 0
std::unordered_map<std::string, int> emptyGlobalUnorderedMap;
// shows: globalUnorderedMultiMap = size 2 { [1] = 10, [1] = 11 }
std::unordered_multimap<int, int> globalUnorderedMultiMap { { 1, 10 }, { 1, 11 } };
// shows: emptyGlobalUnorderedMultiMap = size 0
std::unordered_multimap<int, int> emptyGlobalUnorderedMultiMap;
// shows: globalUnorderedSet = size 3 { [0] = 3, [1] = 2, [2] = 1 }
std::unordered_set<int> globalUnorderedSet { 1, 2, 3 };
// shows: emptyGlobalUnorderedSet = size 0
std::unordered_set<int> emptyGlobalUnorderedSet;
// shows: globalUnorderedMultiSet = size 2 { [0] = 7, [1] = 7 }
std::unordered_multiset<int> globalUnorderedMultiSet { 7, 7 };
// shows: emptyGlobalUnorderedMultiSet = size 0
std::unordered_multiset<int> emptyGlobalUnorderedMultiSet;
// shows: globalPair = (1, 99 'c')
std::pair<int, char> globalPair { 1, 'c' };
// shows: globalTuple = (1, 2.5, "z")
std::tuple<int, double, std::string> globalTuple { 1, 2.5, "z" };
// shows: emptyGlobalTuple = ()
std::tuple<> emptyGlobalTuple;
// shows: globalOptional = 5
std::optional<int> globalOptional = 5;
// shows: emptyGlobalOptional = empty
std::optional<int> emptyGlobalOptional;
// shows: globalVariant = "text"
std::variant<int, std::string> globalVariant = "text";
// shows: globalFirstVariant = 12
std::variant<int, std::string> globalFirstVariant = 12;
// shows: globalExpected = 3
std::expected<int, std::string> globalExpected = 3;
// shows: globalUnexpected = error "bad"
std::expected<int, std::string> globalUnexpected = std::unexpected { "bad" };
// shows: globalUniquePointer = 21
std::unique_ptr<int> globalUniquePointer = std::make_unique<int>(21);
// shows: emptyGlobalUniquePointer = null
std::unique_ptr<int> emptyGlobalUniquePointer;
// shows: globalSharedPointer = 31
std::shared_ptr<int> globalSharedPointer = std::make_shared<int>(31);
// shows: emptyGlobalSharedPointer = null
std::shared_ptr<int> emptyGlobalSharedPointer;
// shows: globalWeakPointer = may have expired { * = 31 }
std::weak_ptr<int> globalWeakPointer { globalSharedPointer };
// shows: emptyGlobalWeakPointer = null
std::weak_ptr<int> emptyGlobalWeakPointer;
// shows: globalStack = size 2 { [0] = 1, [1] = 2 }
std::stack<int> globalStack { { 1, 2 } };
// shows: emptyGlobalStack = size 0
std::stack<int> emptyGlobalStack;
// shows: globalQueue = size 2 { [0] = 4, [1] = 5 }
std::queue<int> globalQueue { { 4, 5 } };
// shows: emptyGlobalQueue = size 0
std::queue<int> emptyGlobalQueue;
// shows: globalPriorityQueue = size 3 { [0] = 3, [1] = 1, [2] = 2 }
std::priority_queue<int> globalPriorityQueue { {}, { 1, 3, 2 } };
// shows: emptyGlobalPriorityQueue = size 0
std::priority_queue<int> emptyGlobalPriorityQueue;

namespace
{

int globals()
{
    EXPECT(globalShortString == "hello"); // stop: globals
    EXPECT(emptyGlobalString.empty());
    EXPECT(globalLongString.size() == 43);
    EXPECT(globalStringView.size() == 16);
    EXPECT(emptyGlobalStringView.empty());
    EXPECT(globalVector.size() == 3 && globalVector[2] == 3);
    EXPECT(emptyGlobalVector.empty());
    EXPECT(globalStrings.size() == 2 && globalStrings[1] == "bc");
    EXPECT(globalBits.size() == 3 && globalBits[2]);
    EXPECT(emptyGlobalBits.empty());
    EXPECT(globalArray[0] == 4 && globalArray[2] == 6);
    EXPECT(emptyGlobalArray.empty());
    EXPECT(globalSpan.size() == 3 && globalSpan[1] == 2);
    EXPECT(emptyGlobalSpan.empty());
    EXPECT(globalFixedSpan[1] == 5);
    EXPECT(globalDeque.size() == 3 && globalDeque[0] == 1 && globalDeque[2] == 3);
    EXPECT(emptyGlobalDeque.empty());
    EXPECT(globalList.front() == 1 && globalList.back() == 2);
    EXPECT(emptyGlobalList.empty());
    EXPECT(globalForwardList.front() == 5 && *std::next(globalForwardList.begin()) == 6);
    EXPECT(emptyGlobalForwardList.empty());
    EXPECT(globalMap.size() == 3 && globalMap.begin()->second == "a");
    EXPECT(emptyGlobalMap.empty());
    EXPECT(globalMultiMap.size() == 3 && std::next(globalMultiMap.begin())->second == 11);
    EXPECT(emptyGlobalMultiMap.empty());
    EXPECT(globalSet.size() == 3 && *globalSet.begin() == 1);
    EXPECT(emptyGlobalSet.empty());
    EXPECT(globalMultiSet.size() == 3 && *globalMultiSet.rbegin() == 2);
    EXPECT(emptyGlobalMultiSet.empty());
    EXPECT(globalUnorderedMap.size() == 1 && globalUnorderedMap.begin()->second == 1);
    EXPECT(emptyGlobalUnorderedMap.empty());
    EXPECT(globalUnorderedMultiMap.size() == 2 && globalUnorderedMultiMap.begin()->second == 10);
    EXPECT(emptyGlobalUnorderedMultiMap.empty());
    EXPECT(globalUnorderedSet.size() == 3 && *globalUnorderedSet.begin() == 3);
    EXPECT(emptyGlobalUnorderedSet.empty());
    EXPECT(globalUnorderedMultiSet.size() == 2 && *globalUnorderedMultiSet.begin() == 7);
    EXPECT(emptyGlobalUnorderedMultiSet.empty());
    EXPECT(globalPair.first == 1 && globalPair.second == 'c');
    EXPECT(std::get<0>(globalTuple) == 1 && std::get<2>(globalTuple) == "z");
    EXPECT(globalOptional == 5);
    EXPECT(!emptyGlobalOptional.has_value());
    EXPECT(globalVariant.index() == 1);
    EXPECT(globalFirstVariant.index() == 0 && std::get<0>(globalFirstVariant) == 12);
    EXPECT(globalExpected.has_value() && *globalExpected == 3);
    EXPECT(!globalUnexpected.has_value() && globalUnexpected.error() == "bad");
    EXPECT(*globalUniquePointer == 21);
    EXPECT(emptyGlobalUniquePointer == nullptr);
    EXPECT(*globalSharedPointer == 31);
    EXPECT(emptyGlobalSharedPointer == nullptr);
    EXPECT(globalWeakPointer.use_count() == 1);
    EXPECT(emptyGlobalWeakPointer.expired());
    EXPECT(globalStack.size() == 2 && globalStack.top() == 2);
    EXPECT(emptyGlobalStack.empty());
    EXPECT(globalQueue.size() == 2 && globalQueue.front() == 4);
    EXPECT(emptyGlobalQueue.empty());
    EXPECT(globalPriorityQueue.size() == 3 && globalPriorityQueue.top() == 3);
    EXPECT(emptyGlobalPriorityQueue.empty());
    return 0;
}

int locals()
{
    // shows: localShortString = "local \"text\""
    std::string localShortString = "local \"text\"";
    // shows: emptyLocalString = ""
    std::string emptyLocalString;
    // shows: localLongString = "another text too long to lie in the string itself"
    std::string localLongString = "another text too long to lie in the string itself";
    // shows: localStringView = "cut off"
    std::string_view localStringView = std::string_view { "cut off here" }.substr(0, 7);
    // shows: emptyLocalStringView = ""
    std::string_view emptyLocalStringView;
    // shows: localVector = size 2 { [0] = 40, [1] = 50 }
    std::vector<int> localVector { 40, 50 };
    // shows: emptyLocalVector = size 0
    std::vector<int> emptyLocalVector;
    // shows: localStrings = size 1 { [0] = "d" }
    std::vector<std::string> localStrings { "d" };
    std::vector<bool> localBits { false, true };
    std::vector<bool> emptyLocalBits;
    // shows: localArray = size 3 { [0] = 7, [1] = 8, [2] = 9 }
    std::array<int, 3> localArray { 7, 8, 9 };
    // shows: emptyLocalArray = size 0
    std::array<int, 0> emptyLocalArray;
    // shows: localSpan = size 2 { [0] = 40, [1] = 50 }
    std::span<int> localSpan { localVector };
    // shows: emptyLocalSpan = size 0
    std::span<int> emptyLocalSpan;
    // shows: localFixedSpan = size 3 { [0] = 7, [1] = 8, [2] = 9 }
    std::span<int, 3> localFixedSpan { localArray };
    // shows: localDeque = size 3 { [0] = 4, [1] = 5, [2] = 6 }
    std::deque<int> localDeque = inTwoBlocks(4, 5, 6);
    // shows: emptyLocalDeque = size 0
    std::deque<int> emptyLocalDeque;
    // shows: localList = size 3 { [0] = 3, [1] = 4, [2] = 5 }
    std::list<int> localList { 3, 4, 5 };
    // shows: emptyLocalList = size 0
    std::list<int> emptyLocalList;
    // shows: localForwardList = size 1 { [0] = 7 }
    std::forward_list<int> localForwardList { 7 };
    // shows: emptyLocalForwardList = size 0
    std::forward_list<int> emptyLocalForwardList;
    // shows: localMap = size 1 { [9] = "i" }
    std::map<int, std::string> localMap { { 9, "i" } };
    // shows: emptyLocalMap = size 0
    std::map<int, std::string> emptyLocalMap;
    // shows: localMultiMap = size 2 { [4] = 40, [4] = 41 }
    std::multimap<int, int> localMultiMap { { 4, 40 }, { 4, 41 } };
    // shows: emptyLocalMultiMap = size 0
    std::multimap<int, int> emptyLocalMultiMap;
    // shows: localSet = size 2 { [0] = 7, [1] = 8 }
    std::set<int> localSet { 8, 7 };
    // shows: emptyLocalSet = size 0
    std::set<int> emptyLocalSet;
    // shows: localMultiSet = size 2 { [0] = 6, [1] = 6 }
    std::multiset<int> localMultiSet { 6, 6 };
    // shows: emptyLocalMultiSet = size 0
    std::multiset<int> emptyLocalMultiSet;
    // shows: localUnorderedMap = size 1 { ["two"] = 2 }
    std::unordered_map<std::string, int> localUnorderedMap { { "two", 2 } };
    // shows: emptyLocalUnorderedMap = size 0
    std::unordered_map<std::string, int> emptyLocalUnorderedMap;
    // shows: localUnorderedMultiMap = size 1 { [5] = 50 }
    std::unordered_multimap<int, int> localUnorderedMultiMap { { 5, 50 } };
    // shows: emptyLocalUnorderedMultiMap = size 0
    std::unordered_multimap<int, int> emptyLocalUnorderedMultiMap;
    // shows: localUnorderedSet = size 1 { [0] = 4 }
    std::unordered_set<int> localUnorderedSet { 4 };
    // shows: emptyLocalUnorderedSet = size 0
    std::unordered_set<int> emptyLocalUnorderedSet;
    // shows: localUnorderedMultiSet = size 1 { [0] = 8 }
    std::unordered_multiset<int> localUnorderedMultiSet { 8 };
    // shows: emptyLocalUnorderedMultiSet = size 0
    std::unordered_multiset<int> emptyLocalUnorderedMultiSet;
    // shows: localPair = (2, 100 'd')
    std::pair<int, char> localPair { 2, 'd' };
    // shows: localTuple = (3, 4.5, "y")
    std::tuple<int, double, std::string> localTuple { 3, 4.5, "y" };
    // shows: emptyLocalTuple = ()
    [[maybe_unused]] std::tuple<> emptyLocalTuple;
    // shows: localOptional = 6
    std::optional<int> localOptional = 6;
    // shows: emptyLocalOptional = empty
    std::optional<int> emptyLocalOptional;
    // shows: localVariant = "other"
    std::variant<int, std::string> localVariant = "other";
    // shows: localFirstVariant = 13
    std::variant<int, std::string> localFirstVariant = 13;
    // shows: localExpected = 4
    std::expected<int, std::string> localExpected = 4;
    // shows: localUnexpected = error "worse"
    std::expected<int, std::string> localUnexpected = std::unexpected { "worse" };
    // shows: localUniquePointer = 22
    std::unique_ptr<int> localUniquePointer = std::make_unique<int>(22);
    // shows: emptyLocalUniquePointer = null
    std::unique_ptr<int> emptyLocalUniquePointer;
    // shows: localSharedPointer = 32
    std::shared_ptr<int> localSharedPointer = std::make_shared<int>(32);
    // shows: emptyLocalSharedPointer = null
    std::shared_ptr<int> emptyLocalSharedPointer;
    // shows: localWeakPointer = may have expired { * = 32 }
    std::weak_ptr<int> localWeakPointer { localSharedPointer };
    // shows: emptyLocalWeakPointer = null
    std::weak_ptr<int> emptyLocalWeakPointer;
    // shows: localStack = size 1 { [0] = 3 }
    std::stack<int> localStack { { 3 } };
    // shows: emptyLocalStack = size 0
    std::stack<int> emptyLocalStack;
    // shows: localQueue = size 1 { [0] = 6 }
    std::queue<int> localQueue { { 6 } };
    // shows: emptyLocalQueue = size 0
    std::queue<int> emptyLocalQueue;
    // shows: localPriorityQueue = size 2 { [0] = 8, [1] = 7 }
    std::priority_queue<int> localPriorityQueue { {}, { 7, 8 } };
    // shows: emptyLocalPriorityQueue = size 0
    std::priority_queue<int> emptyLocalPriorityQueue;

    EXPECT(localShortString.size() == 12); // stop: locals
    EXPECT(emptyLocalString.empty());
    EXPECT(localLongString.size() == 49);
    EXPECT(localStringView.size() == 7);
    EXPECT(emptyLocalStringView.empty());
    EXPECT(localVector.size() == 2 && localVector[1] == 50);
    EXPECT(emptyLocalVector.empty());
    EXPECT(localStrings.size() == 1 && localStrings[0] == "d");
    EXPECT(localBits.size() == 2 && localBits[1]);
    EXPECT(emptyLocalBits.empty());
    EXPECT(localArray[0] == 7 && localArray[2] == 9);
    EXPECT(emptyLocalArray.empty());
    EXPECT(localSpan.size() == 2 && localSpan[0] == 40);
    EXPECT(emptyLocalSpan.empty());
    EXPECT(localFixedSpan[1] == 8);
    EXPECT(localDeque.size() == 3 && localDeque[0] == 4 && localDeque[2] == 6);
    EXPECT(emptyLocalDeque.empty());
    EXPECT(localList.size() == 3 && localList.back() == 5);
    EXPECT(emptyLocalList.empty());
    EXPECT(localForwardList.front() == 7);
    EXPECT(emptyLocalForwardList.empty());
    EXPECT(localMap.size() == 1 && localMap.begin()->second == "i");
    EXPECT(emptyLocalMap.empty());
    EXPECT(localMultiMap.size() == 2 && localMultiMap.begin()->second == 40);
    EXPECT(emptyLocalMultiMap.empty());
    EXPECT(localSet.size() == 2 && *localSet.begin() == 7);
    EXPECT(emptyLocalSet.empty());
    EXPECT(localMultiSet.size() == 2 && *localMultiSet.begin() == 6);
    EXPECT(emptyLocalMultiSet.empty());
    EXPECT(localUnorderedMap.size() == 1 && localUnorderedMap.begin()->second == 2);
    EXPECT(emptyLocalUnorderedMap.empty());
    EXPECT(localUnorderedMultiMap.size() == 1 && localUnorderedMultiMap.begin()->second == 50);
    EXPECT(emptyLocalUnorderedMultiMap.empty());
    EXPECT(localUnorderedSet.size() == 1 && *localUnorderedSet.begin() == 4);
    EXPECT(emptyLocalUnorderedSet.empty());
    EXPECT(localUnorderedMultiSet.size() == 1 && *localUnorderedMultiSet.begin() == 8);
    EXPECT(emptyLocalUnorderedMultiSet.empty());
    EXPECT(localPair.first == 2 && localPair.second == 'd');
    EXPECT(std::get<1>(localTuple) == 4.5 && std::get<2>(localTuple) == "y");
    EXPECT(localOptional == 6);
    EXPECT(!emptyLocalOptional.has_value());
    EXPECT(localVariant.index() == 1);
    EXPECT(localFirstVariant.index() == 0 && std::get<0>(localFirstVariant) == 13);
    EXPECT(localExpected.has_value() && *localExpected == 4);
    EXPECT(!localUnexpected.has_value() && localUnexpected.error() == "worse");
    EXPECT(*localUniquePointer == 22);
    EXPECT(emptyLocalUniquePointer == nullptr);
    EXPECT(*localSharedPointer == 32);
    EXPECT(emptyLocalSharedPointer == nullptr);
    EXPECT(localWeakPointer.use_count() == 1);
    EXPECT(emptyLocalWeakPointer.expired());
    EXPECT(localStack.top() == 3);
    EXPECT(emptyLocalStack.empty());
    EXPECT(localQueue.front() == 6);
    EXPECT(emptyLocalQueue.empty());
    EXPECT(localPriorityQueue.top() == 8);
    EXPECT(emptyLocalPriorityQueue.empty());
    return 0;
}

/// An element whose copying has a stop: it is met inside of push_back(), before the vector counts the
/// element.
struct Tracked
{
    int id;

    explicit Tracked(int number): id { number } {}
    Tracked(Tracked const& other): id { other.id }
    {
        id += 100; // stop: inside-push-back
    }
};

int growing()
{
    // shows at inside-push-back: tracked = size 0
    // shows at grown: tracked = size 2 { [0] = { id = 101 }, [1] = { id = 102 } }
    std::vector<Tracked> tracked;
    tracked.reserve(2);
    // shows: element = { id = 1 }
    Tracked const element { 1 };
    tracked.push_back(element); // stop: push-back
    tracked.push_back(Tracked { 2 });
    // The storage is full: this one moves the others to a new place.
    std::vector<int> numbers { 1, 2 };
    numbers.push_back(3); // stop: push-back-grows
    // shows at insert: names = size 0
    std::map<int, std::string> names;
    names.insert({ 1, "one" }); // stop: insert
    // shows: last = 3
    int const last = numbers.back();

    EXPECT(tracked.size() == 2 && tracked[0].id == 101 && tracked[1].id == 102); // stop: grown
    EXPECT(numbers.size() == 3 && last == 3 && names.begin()->second == "one");
    return 0;
}

/// Containers in containers, and an argument that is one.
int nested(std::vector<Item> const& items)
{
    // shows: items = size 2 { [0] = { id = 1, name = "first" }, [1] = { id = 2, name = empty } }
    // shows: groups = size 2 { ["even"] = size 1 { [0] = 2 }, ["odd"] = size 2 { [0] = 1, [1] = 3 } }
    std::map<std::string, std::vector<int>> groups { { "odd", { 1, 3 } }, { "even", { 2 } } };
    // shows: found = (1, "one")
    std::optional<std::pair<int, std::string>> found { { 1, "one" } };

    EXPECT(items.size() == 2 && items[0].name == "first" && !items[1].name); // stop: nested
    EXPECT(groups.begin()->second[0] == 2 && groups.size() == 2);
    EXPECT(found->first == 1 && found->second == "one");
    return 0;
}

/// Types within functions are in the debug information by their bare names, so these containers of two
/// functions, and of two instances of a template, are of types with the same names.
int firstLocal()
{
    struct Local
    {
        int a;
    };
    // shows: firstList = size 1 { [0] = { a = 11 } }
    std::list<Local> firstList { { 11 } };
    EXPECT(firstList.front().a == 11); // stop: first-local
    return 0;
}

int secondLocal()
{
    struct Local
    {
        long long z;
        short b;
    };
    // shows: secondList = size 1 { [0] = { z = 21, b = 22 } }
    std::list<Local> secondList { { 21, 22 } };
    EXPECT(secondList.front().z == 21); // stop: second-local
    return 0;
}

template <typename T>
int cached(T value)
{
    struct Entry
    {
        T value;
        int hits;
    };
    // shows at instance: cache = size 1 { [1] = { value = 8589934592, hits = 7 } }
    std::map<int, Entry> cache { { 1, { value, 7 } } };
    // Only the second instance comes to the stop.
    if constexpr (sizeof(T) > 1)
        EXPECT(cache.at(1).value == value && cache.at(1).hits == 7); // stop: instance
    return 0;
}

int ofInstances()
{
    int failure = cached('x');
    if (failure == 0)
        failure = cached(8589934592LL);
    return failure;
}

/// Keys whose texts do not tell which they are, and a deque that was larger once.
int unusual()
{
    // shows: lengths = size 2 { [0] = (size 2, 1) { first = size 2 { [0] = 1, [1] = 2 }, second = 1 },
    // [1] = (size 2, 2) { first = size 2 { [0] = 3, [1] = 4 }, second = 2 } }
    std::map<std::vector<int>, int> lengths { { { 1, 2 }, 1 }, { { 3, 4 }, 2 } };
    // shows: many = size 9
    std::deque<int> many;
    for (int index = 0; index < 1500; ++index)
        many.push_back(index);
    while (many.size() > 9)
        many.pop_front();
    EXPECT(lengths.size() == 2 && many[0] == 1491); // stop: unusual
    return 0;
}

/// Each line marked `changes:` changes one container, and a test looks at it at every line of the library on
/// the way.
int changing()
{
    std::vector<int> row { 1, 2, 3 };                                        // changes: row
    row.erase(row.begin());                                                  // changes: row
    row.insert(row.begin(), 4);                                              // changes: row
    row.push_back(5);                                                        // changes: row
    std::list<int> chain { 1, 2, 3 };                                        // changes: chain
    chain.erase(chain.begin());                                              // changes: chain
    chain.push_front(5);                                                     // changes: chain
    std::map<int, std::string> names { { 1, "a" }, { 2, "b" }, { 3, "c" } }; // changes: names
    names.erase(2);                                                          // changes: names
    names.insert({ 4, "a text too long to lie in the string" });             // changes: names
    std::unordered_set<int> hashed { 1, 2 };                                 // changes: hashed
    hashed.insert(3);                                                        // changes: hashed
    hashed.rehash(20);                                                       // changes: hashed
    hashed.erase(2);                                                         // changes: hashed
    std::deque<int> both { 1, 2 };                                           // changes: both
    both.push_front(0);                                                      // changes: both
    both.pop_back();                                                         // changes: both
    std::string text = "short";                                              // changes: text
    text += ", and then too long to lie in the string";                      // changes: text
    std::optional<std::string> maybe = "set";                                // changes: maybe
    maybe.reset();                                                           // changes: maybe
    std::variant<int, std::string> either = 1;                               // changes: either
    either = "other";                                                        // changes: either
    EXPECT(row.size() == 4 && row[0] == 4 && row[3] == 5);                   // stop: changed
    EXPECT(chain.size() == 3 && chain.front() == 5);
    EXPECT(names.size() == 3 && names.rbegin()->first == 4);
    EXPECT(hashed.size() == 2 && hashed.bucket_count() >= 20);
    EXPECT(both.size() == 2 && both.back() == 1);
    EXPECT(text.size() == 45);
    EXPECT(!maybe && either.index() == 1);
    return 0;
} // changes: names

} // namespace

/// Nobody calls it: the linker drops its code, and its debug information stays.
int dropped(std::vector<int> const& values)
{
    int const never = values.front();
    return never;
}

/// returns: 63
extern "C" __attribute__((export_name("run"))) int run()
{
    int failure = globals();
    if (failure == 0)
        failure = locals();
    if (failure == 0)
        failure = growing();
    if (failure == 0)
        failure = nested({ { .id = 1, .name = "first" }, { .id = 2, .name = std::nullopt } });
    if (failure == 0)
        failure = firstLocal();
    if (failure == 0)
        failure = secondLocal();
    if (failure == 0)
        failure = ofInstances();
    if (failure == 0)
        failure = unusual();
    if (failure == 0)
        failure = changing();
    if (failure != 0)
        return failure;
    return 63; // stop: run
}
