// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/NameSearch.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;
    using Kind = Meaning::Kind;
    using Standing = Meaning::Standing;

    /// How deep things may be in each other, and how far `using` may lead: far beyond any program.
    constexpr auto MostScopes = 64;

    /// The most things that one place may have under a name, for each one more is compared with them.
    constexpr auto MostMeanings = std::size_t { 1024 };

    /// What `this` is called in the entries of arguments, and in those of a lambda's captures.
    constexpr auto This = std::string_view { "this" };

    constexpr auto NotIndexed =
        std::string_view { "there is too much debug information here to look for names" };
    constexpr auto TooMany = std::string_view { "there are too many of this name" };
    constexpr auto TooDeep = std::string_view { "the scopes are too deeply nested" };
    constexpr auto OneUnitOnly =
        std::string_view { "only what was compiled together with the function was searched" };
    constexpr auto BlockUnknown = std::string_view {
        "the debug information does not tell in which block of the function it is, and there is another one"
    };
    constexpr auto LeftOut =
        std::string_view { "the compiler left out a variable of this name that may be the one meant here" };
    constexpr auto NotRunYet =
        std::string_view { "the line that declares it has not run yet, and there is another one" };
    constexpr auto UnknownKind =
        std::string_view { "something of this name is nearer, of a kind that is not known here" };
    constexpr auto OtherFrame =
        std::string_view { "it is a variable of the function around this one, whose frame is not known" };

    /// The names of the namespaces and types that something is in, the outermost first, without those that a
    /// program leaves out: namespaces that are inline or have no name.
    struct ScopePath
    {
        std::vector<std::string_view> names {};
        std::vector<std::string_view> written {}; ///< The names with those of inline namespaces.
        std::size_t types = 0;                    ///< How many of the names, the last ones, are of types.
        std::optional<dwarf::Entry> innermost {}; ///< The entry of the last of them; nothing for no scope.
        std::optional<dwarf::Entry> function {};  ///< The innermost function around it, if there is one.
        bool isInternal = false;                  ///< Whether it is in a namespace without a name.

        /// Whether it is directly in a namespace.
        [[nodiscard]] bool isNamespace() const noexcept { return types == 0 && !function.has_value(); }
    };

    [[nodiscard]] bool startsWith(std::span<std::string_view const> path,
                                  std::span<std::string_view const> first) noexcept
    {
        return path.size() >= first.size() && std::ranges::equal(path.first(first.size()), first);
    }

    /// Whether a person who writes @p part may mean an entry of this name.
    [[nodiscard]] bool isCalled(std::string_view name, std::string_view part) noexcept
    {
        return name == part || withoutArguments(name) == part;
    }

    /// What one place has under a name. Unless the place says that it was looked through, it was not.
    struct Found
    {
        std::vector<Meaning> meanings {};
        SearchExtent extent = SearchExtent::Partly;
        std::string missed {}; ///< Why it was not looked through; may be empty.

        /// Notes that something was not looked through.
        void miss(std::string_view why)
        {
            extent = SearchExtent::Partly;
            if (missed.empty())
                missed = why;
        }

        /// Takes in what a part of the place has.
        void merge(Found other)
        {
            if (other.extent == SearchExtent::Partly)
                miss(other.missed.empty() ? OneUnitOnly : std::string_view { other.missed });
            for (auto& meaning: other.meanings)
                add(std::move(meaning));
        }

        /// Adds a meaning, unless it is there or there are too many.
        void add(Meaning meaning)
        {
            if (meanings.size() >= MostMeanings)
            {
                miss(TooMany);
                return;
            }
            auto const isSame = [&meaning](Meaning const& each) {
                return each.entry.offset() == meaning.entry.offset() && each.kind == meaning.kind;
            };
            if (std::ranges::none_of(meanings, isSame))
                meanings.push_back(std::move(meaning));
        }
    };

    /// A type or a namespace that a part of a name says.
    struct Scoped
    {
        std::vector<std::string_view> path {}; ///< The names it is in, and its own.
        std::optional<ReachedType> type {};    ///< A type; nothing for a namespace.
    };

    struct FoundScopes
    {
        std::vector<Scoped> scopes {};
        Found searched {};     ///< Only whether all was looked through.
        std::string reason {}; ///< Why those of a level that is further out may be meant; empty if not.

        /// Adds one, unless there are too many.
        void add(Scoped scoped)
        {
            if (scopes.size() < Names::MostOfAName)
                scopes.push_back(std::move(scoped));
            else
                searched.miss(TooMany);
        }

        /// Adds one that is not there yet.
        void addOnce(Scoped scoped)
        {
            auto const isSame = [&scoped](Scoped const& each) {
                return each.path == scoped.path
                       && (each.type.has_value()
                               ? scoped.type.has_value()
                                     && each.type->entry.offset() == scoped.type->entry.offset()
                               : !scoped.type.has_value());
            };
            if (std::ranges::none_of(scopes, isSame))
                add(std::move(scoped));
        }
    };

    /// A place that names are looked for in, one of those a function is in.
    struct Level
    {
        enum class Sort : uint8_t
        {
            Frame,    ///< The frame's function.
            Function, ///< One that a type or a function is in.
            Type,
            Namespace,
        };

        Sort sort = Sort::Namespace;
        std::optional<dwarf::Entry> entry {};  ///< The function or the type.
        Origin origin = Origin::OfTheUnit;     ///< How the search came to the type.
        std::vector<std::string_view> path {}; ///< That of a namespace; empty for what is in none.
        std::optional<std::vector<std::string>> object {}; ///< Meaning::object of the members of a type.
        std::optional<dwarf::Entry> inner {};              ///< What is in a Function; always set for one.
    };

    /// `using namespace`: the names of one namespace count as if they were in another one, around both.
    struct Directive
    {
        std::vector<std::string_view> path {}; ///< The namespace it names.
        std::size_t depth = 0;                 ///< How many names has the path of the one around both.
        Standing standing = Standing::Maybe;
    };

    /// Whether a type is that of a lambda: clang gives it no name, and GCC one that no source has.
    [[nodiscard]] bool isClosure(dwarf::Entry const& type, ReadMeter const& meter)
    {
        auto const name = nameOf(type);
        if (!name.empty())
            return name.starts_with("<lambda");
        auto child = type.firstChild();
        for ([[maybe_unused]] auto const step: std::views::iota(0U, Types::MostMembers))
        {
            if (!child.has_value() || !child->has_value() || meter.left() == 0)
                return false;
            if ((*child)->tag() == Tag::Subprogram && nameOf(**child) == "operator()")
                return true;
            child = (*child)->nextSibling();
        }
        return false;
    }

    /// Whether an entry with a name is a type.
    [[nodiscard]] bool isTypeName(Tag tag) noexcept
    {
        return tag == Tag::Typedef || tag == Tag::TemplateAlias
               || (isScope(tag) && tag != Tag::Subprogram && tag != Tag::Namespace);
    }

    [[nodiscard]] bool isType(dwarf::Entry const& scope)
    {
        return scope.tag() != Tag::Namespace && scope.tag() != Tag::Subprogram;
    }

    /// Whether the structures and enumerations of a unit's language have names of their own kind, which hide
    /// no variable.
    [[nodiscard]] bool isInC(dwarf::Unit const& unit)
    {
        constexpr auto Languages = std::to_array<uint64_t>({ 0x01, 0x02, 0x0C, 0x1D, 0x2C });
        auto const root = unit.root();
        auto const language = root.has_value() ? numberOf(*root, At::Language) : std::nullopt;
        return language.has_value() && std::ranges::contains(Languages, *language);
    }

    /// Whether a variable is where no frame counts: at an address, or a constant.
    [[nodiscard]] bool needsNoFrame(dwarf::Entry const& variable)
    {
        auto const location = variable.attribute(At::Location).value_or(std::nullopt);
        if (!location.has_value())
            return attributeOf(variable, At::ConstValue).has_value();
        // DW_OP_addr and DW_OP_addrx.
        constexpr auto Addresses = std::to_array({ std::byte { 0x03 }, std::byte { 0xA1 } });
        auto const expression = location->asExpression();
        return expression.has_value() && !expression->empty()
               && std::ranges::contains(Addresses, expression->front());
    }

    /// A number that an entry, or what it completes, says.
    [[nodiscard]] std::optional<uint64_t> saidNumber(dwarf::Entry const& entry, At name)
    {
        auto const attribute = attributeOf(entry, name);
        auto const number = attribute.has_value() ? attribute->asUnsigned() : dwarf::Expected<uint64_t> {};
        return attribute.has_value() && number.has_value() ? std::optional { *number } : std::nullopt;
    }

    /// The file and the line that an entry, or what it completes, says.
    using FileAndLine = std::pair<std::optional<uint64_t>, std::optional<uint64_t>>;

    [[nodiscard]] FileAndLine declaredAt(dwarf::Entry const& entry)
    {
        return { saidNumber(entry, At::DeclFile), saidNumber(entry, At::DeclLine) };
    }

    /// The name that a `using` or an alias brings.
    [[nodiscard]] std::string_view nameOfImport(dwarf::Entry const& import,
                                                std::optional<dwarf::Entry> const& target)
    {
        auto const own = nameOf(import);
        return own.empty() && target.has_value() ? nameOf(declarationOf(*target)) : own;
    }

    /// What a `using` or an alias leads to, through other ones.
    [[nodiscard]] std::optional<dwarf::Entry> targetOf(dwarf::Entry const& import)
    {
        auto current = import;
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
        {
            auto const attribute = current.attribute(At::Import);
            if (!attribute.has_value() || !attribute->has_value())
                return std::nullopt;
            auto const target = (*attribute)->asReference();
            if (!target.has_value())
                return std::nullopt;
            if (target->tag() != Tag::ImportedDeclaration)
                return *target;
            current = *target;
        }
        return std::nullopt;
    }

    /// What the linkage name of a static member tells of the template arguments of its class.
    enum class ArgumentsInLinkage : uint8_t
    {
        NotTold,        ///< There is no such name, or it is not one of the Itanium ABI.
        MaybeOfOneUnit, ///< It may name something in a function or in a namespace without a name.
        OfAllUnits,     ///< Whatever it names, all units mean the same by it.
    };

    /// Reads it from the definition of the member. No more is asked of the name than what it has in it, for
    /// it may be any text.
    [[nodiscard]] ArgumentsInLinkage argumentsInLinkageOf(dwarf::Entry const& definition)
    {
        auto const linkage = attributeOf(definition, At::LinkageName);
        if (!linkage.has_value())
            return ArgumentsInLinkage::NotTold;
        auto const name = linkage->asString(LongestName);
        if (!name.has_value())
            return ArgumentsInLinkage::MaybeOfOneUnit;
        constexpr auto Mangled = std::string_view { "_Z" };
        if (!name->starts_with(Mangled))
            return ArgumentsInLinkage::NotTold;
        // `_ZN4CellIZ5localvE6SharedE5countE`: a Z begins what is in a function, and the address of
        // something. It may also be a letter of an identifier, which is not worth telling apart.
        auto const nested = name->substr(Mangled.size());
        auto const isOfAllUnits = nested.starts_with('N') && nested.ends_with('E') && !nested.contains('Z')
                                  && !nested.contains("_GLOBAL__N");
        return isOfAllUnits ? ArgumentsInLinkage::OfAllUnits : ArgumentsInLinkage::MaybeOfOneUnit;
    }

    /// One search, for one name.
    class Search
    {
      public:
        Search(NameSources const& sources, FrameView const& frame, QualifiedName const& name):
            _sources { &sources },
            _frame { &frame },
            _name { &name },
            _unit { &declarationOf(frame.scope).unit() },
            _index { sources.names.get().indexOf(*_unit) },
            _meter { sources.info.get().counters(), sources.budget },
            _types { sources.names,
                     &sources.completeTypes.get(),
                     { .meter = &_meter, .indexed = &_indexed } },
            _isInC { isInC(*_unit) },
            _declared { declaredAt(frame.scope) },
            _own { variablesOf(frame, &_meter) }
        {
            if (!name.parts().empty())
                _wanted = name.parts().back();
            findLevels();
        }

        [[nodiscard]] NameAnswer answer();

      private:
        // What a search goes through.
        void findLevels();
        void addNamespaces(std::vector<std::string_view> const& path);
        /// The `using namespace` that count for the function. They are looked for once, and not before the
        /// search comes to the namespaces: whatever is nearer hides what they bring.
        [[nodiscard]] std::span<Directive const> directives();
        void findDirectives();
        /// Whether the search may read on. If not, it leaves a doubt.
        [[nodiscard]] bool mayRead();
        /// The index of a unit; IndexedUnits says whether making it counts.
        [[nodiscard]] std::shared_ptr<UnitIndex const> indexOf(dwarf::Unit const& unit);
        /// What the index over all units has, which must be there. It is made once, and does not count.
        [[nodiscard]] NamesInUnits inAllUnits(QualifiedName const& name);
        /// What `using` and aliases bring into what is called @p path, in the order of the unit.
        [[nodiscard]] std::span<dwarf::Entry const> importsIn(std::span<std::string_view const> path);
        void readImports();
        void addDirective(dwarf::Entry const& import,
                          std::span<std::string_view const> from,
                          Standing standing);

        // The name without what it is in.
        [[nodiscard]] Found inLevel(Level const& level);
        [[nodiscard]] Found inFrame();
        [[nodiscard]] Found meantByOther(OtherName const& other);
        [[nodiscard]] Found inFunction(Level const& level);
        [[nodiscard]] Found inType(ReachedType const& type,
                                   std::optional<std::vector<std::string>> const& object);
        /// What a type has of the name itself.
        struct Body
        {
            Found found {};
            std::vector<ReachedType> bases {}; ///< The entries that name them, reached as the type itself.
            std::optional<dwarf::Entry> parameter {}; ///< Of the template that the type is an instance of.
        };

        /// Searches what one entry has of a type.
        void searchBody(ReachedType const& reached,
                        std::optional<std::vector<std::string>> const& object,
                        std::set<uint64_t>& seen,
                        uint32_t& share,
                        Body& to);
        void searchType(ReachedType const& type,
                        std::optional<std::vector<std::string>> const& object,
                        std::set<uint64_t>& seen,
                        uint32_t& share,
                        Found& result);
        /// What a namespace has. There must be an index.
        [[nodiscard]] Found inNamespace(std::span<std::string_view const> path);
        [[nodiscard]] Found inOtherUnits(std::span<std::string_view const> path);
        [[nodiscard]] Found inUnit(dwarf::Unit const& unit, std::span<std::string_view const> path);

        // What the name is in.
        [[nodiscard]] FoundScopes scopesIn(Level const& level, std::string_view part);
        [[nodiscard]] FoundScopes scopesOf(FrameVariables const& all, std::string_view part);
        [[nodiscard]] FoundScopes scopesInType(ReachedType const& type, std::string_view part);
        [[nodiscard]] FoundScopes scopesInNamespace(std::span<std::string_view const> path,
                                                    std::string_view part);
        /// Adds the namespaces and types called @p part in @p path that only other units have.
        void addScopesOfOtherUnits(std::span<std::string_view const> path,
                                   std::string_view part,
                                   FoundScopes& result);
        [[nodiscard]] FoundScopes scopesOfName();
        [[nodiscard]] Found inScoped(Scoped const& scoped);

        // Small things.
        [[nodiscard]] ScopePath const& pathOf(dwarf::Entry const& scope);
        [[nodiscard]] ScopePath readPathOf(dwarf::Entry const& scope);
        [[nodiscard]] ScopePath pathAround(dwarf::Entry const& entry);
        [[nodiscard]] std::vector<ReachedType> withBases(ReachedType const& type, Found& searched);
        [[nodiscard]] std::optional<Scoped> scopedOf(ReachedType const& reached);
        [[nodiscard]] Found meantBy(dwarf::Entry const& import,
                                    Standing standing,
                                    std::string_view reason,
                                    Origin origin = Origin::OfTheUnit);
        void addEnumerators(ReachedType const& enumeration,
                            Standing standing,
                            std::string_view reason,
                            Found& to);
        void addStatic(ReachedType const& reached, Found& to);
        [[nodiscard]] Found definitionsElsewhere(dwarf::Entry const& declaration);
        [[nodiscard]] Standing standingOf(dwarf::Entry const& entry) const;
        [[nodiscard]] DeclaredWhere whereDeclared(dwarf::Entry const& variable);
        [[nodiscard]] std::optional<Meaning> fartherOff();
        [[nodiscard]] std::optional<dwarf::Entry> ownEntry(uint32_t place);
        [[nodiscard]] std::optional<dwarf::Entry> read(dwarf::Expected<dwarf::Entry> const& entry);
        void lose(std::string_view what);
        void addTemplateParameter(ReachedType const& reached, Found& to) const;
        [[nodiscard]] NameAnswer found();

        /// Takes in what a place has, after the nearer ones.
        void take(Found found);

        NameSources const* _sources;
        FrameView const* _frame;
        QualifiedName const* _name;
        dwarf::Unit const* _unit;
        std::shared_ptr<UnitIndex const> _index; ///< Null if the unit is too large.
        IndexedUnits _indexed { *_unit };        ///< The units whose indexes did not count.
        ReadMeter _meter; ///< Of what the search reads, without the indexes that are made only once.
        Types _types;     ///< Reads other units on the same meter.
        bool _isInC;
        FileAndLine _declared; ///< Where the frame's function is.
        FrameVariables _own;
        std::string_view _wanted {}; ///< The last part of the name.
        std::vector<Level> _levels {};
        std::optional<std::vector<Directive>> _directives {}; ///< Nothing before directives() was asked.
        std::map<uint64_t, ScopePath> _paths {};              ///< What pathOf() found, by the scope's place.
        /// The imports of the unit by the names of what they are in; nothing before importsIn() was asked.
        std::optional<std::map<std::vector<std::string_view>, std::vector<dwarf::Entry>>> _imports {};
        std::optional<Meaning> _notYet {}; ///< One that is declared behind the frame's line.
        std::vector<Meaning> _met {};      ///< What it may be, the nearest first.
        std::string _doubt {};             ///< The first one.
        std::string _lost {}; ///< What could not be read, or was too much, wherever that was; the first.
    };

    void Search::lose(std::string_view what)
    {
        if (_lost.empty())
            _lost = what;
    }

    bool Search::mayRead()
    {
        if (_meter.left() > 0)
            return true;
        lose(NotIndexed);
        return false;
    }

    std::shared_ptr<UnitIndex const> Search::indexOf(dwarf::Unit const& unit)
    {
        return _indexed.indexOf(_sources->names, unit, _meter);
    }

    NamesInUnits Search::inAllUnits(QualifiedName const& name)
    {
        return _meter.uncounted([&] { return (*_sources->allUnits)(name); });
    }

    std::optional<dwarf::Entry> Search::read(dwarf::Expected<dwarf::Entry> const& entry)
    {
        if (entry.has_value())
            return *entry;
        lose("an entry that may have this name cannot be read");
        return std::nullopt;
    }

    std::optional<dwarf::Entry> Search::ownEntry(uint32_t place)
    {
        return place != 0 ? read(_unit->entryAt(place)) : std::nullopt;
    }

    ScopePath const& Search::pathOf(dwarf::Entry const& scope)
    {
        auto const known = _paths.find(scope.offset());
        return known != _paths.end() ? known->second
                                     : _paths.emplace(scope.offset(), readPathOf(scope)).first->second;
    }

    ScopePath Search::readPathOf(dwarf::Entry const& scope)
    {
        auto result = ScopePath { .innermost = scope };
        auto const index = indexOf(scope.unit());
        auto current = std::optional { scope };
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
        {
            if (!current.has_value() || index == nullptr)
                break;
            // A definition stands where its declaration does.
            auto const declared = declarationOf(*current);
            auto const name = nameOf(declared);
            if (declared.tag() == Tag::Subprogram)
            {
                result.function = declared;
                break;
            }
            if (declared.tag() != Tag::Namespace)
            {
                result.names.push_back(name);
                ++result.types;
            }
            else if (name.empty())
                result.isInternal = true;
            else if (!hasFlag(declared, At::ExportSymbols))
                result.names.push_back(name);
            if (!name.empty())
                result.written.push_back(name);
            current = index->scopeOf(declared);
        }
        if (current.has_value() && !result.function.has_value() && index != nullptr)
            lose(TooDeep);
        std::ranges::reverse(result.names);
        std::ranges::reverse(result.written);
        return result;
    }

    ScopePath Search::pathAround(dwarf::Entry const& entry)
    {
        auto const declared = declarationOf(entry);
        auto const index = indexOf(declared.unit());
        auto const scope = index != nullptr ? index->scopeOf(declared) : std::nullopt;
        return scope.has_value() ? pathOf(*scope) : ScopePath {};
    }

    void Search::addNamespaces(std::vector<std::string_view> const& path)
    {
        for (auto const count: std::views::iota(std::size_t { 0 }, path.size() + 1) | std::views::reverse)
            _levels.push_back(
                { .sort = Level::Sort::Namespace,
                  .path = { path.begin(), path.begin() + static_cast<std::ptrdiff_t>(count) } });
    }

    void Search::findLevels()
    {
        _levels.push_back({ .sort = Level::Sort::Frame });
        if (_index == nullptr)
            return;
        auto const isThis = [](dwarf::Entry const& argument) {
            return nameOf(declarationOf(argument)) == This;
        };
        auto const object = std::ranges::find_if(_own.arguments, isThis);
        auto const function = declarationOf(_frame->scope);
        auto scope = _index->scopeOf(function);
        using Path = std::optional<std::vector<std::string>>;
        // Where the object of the next type is; a lambda may have captured that of the type it is written in.
        auto next = object != _own.arguments.end() ? Path { std::in_place } : Path {};
        if (next.has_value() && (!scope.has_value() || !isType(*scope)))
        {
            auto const pointee = _types.targetOf(_types.typeOf(*object));
            _levels.push_back({ .sort = Level::Sort::Type,
                                .entry = pointee.actual,
                                .origin = pointee.origin,
                                .object = next });
            next.reset();
        }
        // GNU C and Fortran have functions in functions: then it is no type, but the frame's own function.
        auto inner = function;
        auto captured = Path {};
        auto isFirst = true;
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
        {
            if (!scope.has_value() || scope->tag() == Tag::Namespace)
                break;
            auto const declared = declarationOf(*scope);
            if (scope->tag() == Tag::Subprogram)
                _levels.push_back({ .sort = Level::Sort::Function, .entry = scope, .inner = inner });
            else if (isClosure(declared, _meter))
            {
                _levels.push_back({ .sort = Level::Sort::Type, .entry = declared, .object = next });
                auto const list = _types.membersOf(_types.of(declared));
                auto const hasThis = std::ranges::any_of(list->places, [&](uint32_t place) {
                    auto const member = ownEntry(place);
                    return member.has_value() && nameOf(*member) == This;
                });
                if (isFirst && hasThis)
                    captured = std::vector { std::string { This } };
                next.reset();
            }
            else
            {
                _levels.push_back(
                    { .sort = Level::Sort::Type, .entry = declared, .object = isFirst ? next : captured });
                next.reset();
                captured.reset();
            }
            if (scope->tag() != Tag::Subprogram)
                isFirst = false;
            inner = declared;
            scope = _index->scopeOf(declared);
        }
        // Deeper than any program: the levels end here, and the last one is no namespace.
        if (scope.has_value() && scope->tag() != Tag::Namespace)
            lose(TooDeep);
        if (!scope.has_value() || scope->tag() == Tag::Namespace)
            addNamespaces(scope.has_value() ? pathOf(*scope).names : std::vector<std::string_view> {});
    }

    void Search::addDirective(dwarf::Entry const& import,
                              std::span<std::string_view const> from,
                              Standing standing)
    {
        auto const target = targetOf(import);
        if (!target.has_value() || target->tag() != Tag::Namespace)
        {
            lose("a `using namespace` cannot be read");
            return;
        }
        auto path = pathOf(*target).names;
        auto const common = std::ranges::mismatch(path, from).in1 - path.begin();
        if (std::ranges::contains(*_directives, path, &Directive::path))
            return;
        if (_directives->size() >= static_cast<std::size_t>(MostScopes))
        {
            lose("there are too many `using namespace`");
            return;
        }
        _directives->push_back(
            { .path = std::move(path), .depth = static_cast<std::size_t>(common), .standing = standing });
    }

    std::span<Directive const> Search::directives()
    {
        if (!_directives.has_value())
        {
            _directives.emplace();
            findDirectives();
        }
        return *_directives;
    }

    void Search::readImports()
    {
        _imports.emplace();
        // Many are in one scope, whose names need not be compared for each.
        auto rows = std::unordered_map<uint64_t, std::vector<dwarf::Entry>*> {};
        for (auto const place: _index->imports())
        {
            if (!mayRead())
                return;
            auto const import = ownEntry(place);
            if (!import.has_value())
                continue; // uncovered(read-before)
            auto const scope = _index->scopeOf(declarationOf(*import));
            auto& row = rows[scope.has_value() ? scope->offset() : 0];
            if (row == nullptr)
                row = &(*_imports)[pathAround(*import).names];
            row->push_back(*import);
        }
    }

    std::span<dwarf::Entry const> Search::importsIn(std::span<std::string_view const> path)
    {
        if (!_imports.has_value())
            readImports();
        auto const found = _imports->find({ path.begin(), path.end() });
        return found != _imports->end() ? std::span<dwarf::Entry const> { found->second }
                                        : std::span<dwarf::Entry const> {};
    }

    void Search::findDirectives()
    {
        // They are asked for at a level that is a namespace, which only an index gives, and those come last.
        Require(_index != nullptr && _levels.back().sort == Level::Sort::Namespace);
        auto const innermost = std::ranges::find(_levels, Level::Sort::Namespace, &Level::sort);
        auto const from = innermost->path;
        for (auto const& other: _own.others)
        {
            if (!mayRead())
                return;
            if (other.entry.tag() == Tag::ImportedModule
                && declaredWhere(*_frame, other.entry) != DeclaredWhere::Behind)
                addDirective(
                    other.entry, from, other.inBlock == InBlock::Known ? Standing::Sure : Standing::Maybe);
        }
        for (auto const& level: _levels)
            if (level.sort == Level::Sort::Function)
                for (auto const& other: everythingIn(*level.entry, &_meter).others)
                    if (other.entry.tag() == Tag::ImportedModule && mayRead())
                        addDirective(other.entry, from, Standing::Maybe);
        // Those of the namespaces around the function, in the order of the unit.
        struct Around
        {
            dwarf::Entry import;
            std::size_t depth = 0; ///< How many names has the path of what it is in.
        };
        auto around = std::vector<Around> {};
        for (auto const depth: std::views::iota(std::size_t { 0 }, from.size() + 1))
            for (auto const& import: importsIn(std::span { from }.first(depth)))
                if (import.tag() == Tag::ImportedModule)
                    around.push_back({ .import = import, .depth = depth });
        std::ranges::sort(around, {}, [](Around const& each) { return each.import.offset(); });
        for (auto const& each: around)
        {
            if (!mayRead())
                return;
            addDirective(each.import, std::span { from }.first(each.depth), standingOf(each.import));
        }
        // Those in the namespaces that are named count, too. The list grows meanwhile.
        for (auto const at: std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(MostScopes)))
        {
            if (at >= _directives->size())
                break;
            auto const named = (*_directives)[at];
            auto const first = _directives->size();
            for (auto const& import: importsIn(named.path))
            {
                if (!mayRead())
                    break;
                if (import.tag() == Tag::ImportedModule)
                    addDirective(import, named.path, std::min(named.standing, standingOf(import)));
            }
            for (auto& each: *_directives | std::views::drop(first))
                each.depth = std::min(each.depth, named.depth);
        }
    }

    Standing Search::standingOf(dwarf::Entry const& entry) const
    {
        // What stands behind the function is not what it means, unless there is a declaration before it, of
        // which the debug information says nothing. What another file has stands before it if the function is
        // in the source file: the other one is a header. Between two headers nobody can tell.
        if (&declarationOf(entry).unit() != _unit)
            return Standing::Sure;
        auto const& own = _declared;
        auto const its = declaredAt(entry);
        if (!own.second.has_value() || !its.second.has_value())
            return Standing::Sure;
        auto const isBefore =
            own.first == its.first
                ? *its.second <= *own.second
                : own.first.has_value() && std::ranges::contains(_frame->sourceFiles, *own.first);
        return isBefore ? Standing::Sure : Standing::Maybe;
    }

    DeclaredWhere Search::whereDeclared(dwarf::Entry const& variable)
    {
        auto const where = declaredWhere(*_frame, variable);
        if (where != DeclaredWhere::Unknown || !hasFlag(variable, At::Artificial))
            return where;
        // One that stands for a member of a union without a name has no line, but the member does.
        for (auto const& other: _own.others)
        {
            if (!nameOf(other.entry).empty()
                || (other.entry.tag() != Tag::UnionType && other.entry.tag() != Tag::StructureType))
                continue;
            if (!mayRead())
                break;
            for (auto const place: _types.membersOf(_types.of(other.entry))->places)
                if (auto const member = other.entry.unit().entryAt(place);
                    member.has_value() && nameOf(*member) == _wanted)
                    return declaredWhere(*_frame, *member);
        }
        return where;
    }

    void Search::addEnumerators(ReachedType const& enumeration,
                                Standing standing,
                                std::string_view reason,
                                Found& to)
    {
        auto child = enumeration.entry.firstChild();
        for ([[maybe_unused]] auto const step: std::views::iota(0U, Types::MostMembers))
        {
            if (!child.has_value())
                break;
            if (!child->has_value())
                return;
            if (!mayRead())
                break;
            if ((*child)->tag() == Tag::Enumerator && nameOf(**child) == _wanted)
                to.add({ .kind = Kind::Enumerator,
                         .entry = **child,
                         .enumeration = enumeration.entry,
                         .origin = enumeration.origin,
                         .standing = standing,
                         .reason = std::string { reason } });
            child = (*child)->nextSibling();
        }
        to.miss("an enumeration cannot be read to its end");
    }

    Found Search::meantBy(dwarf::Entry const& import,
                          Standing standing,
                          std::string_view reason,
                          Origin origin)
    {
        auto result = Found { .extent = SearchExtent::Whole };
        auto const target = targetOf(import);
        if (!target.has_value())
        {
            result.miss("a `using` cannot be read");
            return result;
        }
        if (nameOfImport(import, target) != _wanted)
            return result;
        if (target->tag() == Tag::Variable || target->tag() == Tag::Member)
            addStatic({ *target, origin }, result);
        else
            result.add({ .kind = Kind::NoValue, .entry = *target, .standing = Standing::Sure });
        for (auto& meaning: result.meanings)
        {
            meaning.standing = std::min(meaning.standing, standing);
            if (standing == Standing::Maybe)
                meaning.reason = reason;
        }
        return result;
    }

    void Search::addStatic(ReachedType const& reached, Found& to)
    {
        auto const& declaration = reached.entry;
        auto const isDeclared = hasFlag(declaration, At::Declaration);
        auto const index = indexOf(declaration.unit());
        auto const definition =
            isDeclared && index != nullptr ? index->definitionOf(declaration) : std::nullopt;
        if (!isDeclared || definition.has_value() || attributeOf(declaration, At::ConstValue).has_value())
        {
            to.add({ .kind = Kind::Outside,
                     .entry = definition.value_or(declaration),
                     .origin = definition.has_value() ? Origin::OfTheUnit : reached.origin,
                     .standing = Standing::Sure });
            return;
        }
        auto elsewhere = definitionsElsewhere(declaration);
        if (elsewhere.meanings.empty())
            elsewhere.add({ .kind = Kind::Outside,
                            .entry = declaration,
                            .origin = reached.origin,
                            .standing = Standing::Sure });
        to.merge(std::move(elsewhere));
    }

    Found Search::definitionsElsewhere(dwarf::Entry const& declaration)
    {
        auto const around = pathAround(declaration);
        auto result = Found { .extent = SearchExtent::Whole };
        // No other unit can define the member of a class that only this one knows.
        if (around.isInternal || around.function.has_value())
            return result;
        // An instance of a template may be made of another type of the name in each unit. The definition
        // tells by its linkage name, also where its unit only declares the class, and so not what it is made
        // of.
        auto const doubtOfScope = [&](dwarf::Entry const& own,
                                      dwarf::Entry const& its,
                                      dwarf::Entry const& definition) -> std::optional<WhyIncomplete> {
            auto const doubtOf = [&](dwarf::Entry const& described, dwarf::Unit const& user) {
                return _sources->completeTypes.get().doubtOfOneType(described, its, user, _meter, _indexed);
            };
            auto const linkage = argumentsInLinkageOf(definition);
            auto const doubt =
                doubtOf(own, linkage == ArgumentsInLinkage::OfAllUnits ? own.unit() : its.unit());
            return !doubt.has_value() && linkage == ArgumentsInLinkage::MaybeOfOneUnit
                       ? doubtOf(its, its.unit())
                       : doubt;
        };
        auto refused = std::optional<WhyIncomplete> {};
        // The names leave out namespaces that are inline or have no name, and a class in one of these is
        // another one.
        auto const leaveOthersOut = [&](Found found) {
            std::erase_if(found.meanings, [&](Meaning const& meaning) {
                auto const its = pathAround(meaning.entry);
                if (meaning.kind != Kind::Outside || its.isInternal || its.written != around.written)
                    return true;
                if (!around.innermost.has_value() || !its.innermost.has_value())
                    return around.innermost.has_value() != its.innermost.has_value();
                auto const doubt = doubtOfScope(*around.innermost, *its.innermost, meaning.entry);
                refused = refused.has_value() ? refused : doubt;
                return doubt.has_value();
            });
            return found;
        };
        // Another unit may describe the class whose static member the unit of the frame defines.
        if (&declaration.unit() != _unit)
            result.merge(leaveOthersOut(inUnit(*_unit, around.names)));
        if (result.meanings.empty())
            result.merge(leaveOthersOut(inOtherUnits(around.names)));
        // One of those that were left out may be the one after all.
        if (result.meanings.empty() && refused.has_value())
            result.miss(reasonOf(*refused));
        return result;
    }

    void Search::addTemplateParameter(ReachedType const& reached, Found& to) const
    {
        auto const& parameter = reached.entry;
        auto const isTold = parameter.tag() == Tag::TemplateValueParameter
                            && (attributeOf(parameter, At::ConstValue).has_value()
                                || attributeOf(parameter, At::Location).has_value());
        if (isTold)
            to.add({ .kind = Kind::OfTheFrame,
                     .entry = parameter,
                     .origin = reached.origin,
                     .standing = Standing::Sure });
        else if (parameter.tag() == Tag::TemplateValueParameter
                 || parameter.tag() == Tag::GNUTemplateParameterPack)
            to.miss("it is a parameter of the template, whose value the debug information does not tell");
        else
            to.add({ .kind = Kind::NoValue, .entry = parameter, .standing = Standing::Sure });
    }

    Found Search::meantByOther(OtherName const& other)
    {
        auto const& entry = other.entry;
        auto const standing = other.inBlock == InBlock::Known ? Standing::Sure : Standing::Maybe;
        auto result = Found { .extent = SearchExtent::Whole };
        if (declaredWhere(*_frame, entry) == DeclaredWhere::Behind || entry.tag() == Tag::ImportedModule)
            return result;
        if (entry.tag() == Tag::ImportedDeclaration)
            return meantBy(entry, standing, BlockUnknown);
        if (entry.tag() == Tag::EnumerationType && !hasFlag(entry, At::EnumClass))
            addEnumerators({ entry, Origin::OfTheUnit }, standing, BlockUnknown, result);
        if (nameOf(declarationOf(entry)) != _wanted)
            return result;
        if (isTemplateParameter(entry.tag()))
            addTemplateParameter({ entry, Origin::OfTheUnit }, result);
        else if (entry.tag() == Tag::Subprogram)
            result.add({ .kind = Kind::NoValue, .entry = entry, .standing = standing });
        else if (!isTypeName(entry.tag()))
            result.miss(UnknownKind);
        else if (!_isInC)
            result.add({ .kind = Kind::NoValue,
                         .entry = entry,
                         .reason = "a type in the function has this name, too" });
        return result;
    }

    Found Search::inFrame()
    {
        /// What the function has of the name in a block that the frame stands in.
        struct Known
        {
            uint16_t depth = 0;
            Meaning meaning;
        };

        auto result = Found { .extent = SearchExtent::Whole };
        if (_own.extent == SearchExtent::Partly)
            result.miss("the function cannot be read to its end");
        // The `this` of a lambda is what it captured.
        auto const isInClosure =
            _levels.size() > 1 && _levels[1].entry.has_value() && isClosure(*_levels[1].entry, _meter);
        auto const isNamed = [this](dwarf::Entry const& entry) {
            return nameOf(declarationOf(entry)) == _wanted;
        };
        auto known = std::vector<Known> {};
        auto const addVariable = [&](dwarf::Entry const& variable, uint16_t depth) {
            auto const where = whereDeclared(variable);
            auto meaning =
                Meaning { .kind = Kind::OfTheFrame, .entry = variable, .standing = Standing::Sure };
            if (where == DeclaredWhere::Behind)
            {
                if (!_notYet.has_value())
                    _notYet = std::move(meaning);
                return;
            }
            if (where == DeclaredWhere::OnTheLine)
            {
                meaning.standing = Standing::Maybe;
                meaning.reason = NotRunYet;
            }
            known.push_back({ .depth = depth, .meaning = std::move(meaning) });
        };
        auto const kept = _own.locals.size() - _own.leftOut;
        for (auto const at: std::views::iota(std::size_t { 0 }, _own.locals.size()))
        {
            if (!mayRead())
                break;
            if (!isNamed(_own.locals[at]))
                continue;
            if (at < kept)
                addVariable(_own.locals[at], _own.depths[at]);
            else
            {
                result.add({ .kind = Kind::OfTheFrame,
                             .entry = _own.locals[at],
                             .standing = Standing::Maybe,
                             .reason = std::string { LeftOut } });
                result.miss(LeftOut);
            }
        }
        for (auto const& argument: _own.arguments)
            if (mayRead() && isNamed(argument) && !(isInClosure && _wanted == This))
                known.push_back({ .depth = 1,
                                  .meaning = { .kind = Kind::OfTheFrame,
                                               .entry = argument,
                                               .standing = Standing::Sure } });
        for (auto const& other: _own.others)
        {
            if (!mayRead())
                break;
            auto const& entry = other.entry;
            auto const isKnown = other.inBlock == InBlock::Known;
            if (entry.tag() == Tag::Variable)
            {
                if (isKnown && isNamed(entry))
                    addVariable(entry, other.depth);
                else if (isNamed(entry))
                    result.add(
                        { .kind = Kind::OfTheFrame, .entry = entry, .reason = std::string { LeftOut } });
                continue;
            }
            auto here = meantByOther(other);
            if (here.extent == SearchExtent::Partly)
                result.miss(here.missed);
            for (auto& meaning: here.meanings)
                if (isKnown)
                    known.push_back({ .depth = other.depth, .meaning = std::move(meaning) });
                else
                    result.add(std::move(meaning));
        }
        std::ranges::stable_sort(known, std::ranges::greater {}, &Known::depth);
        auto nearest = std::optional<uint16_t> {};
        for (auto& each: known)
        {
            if (nearest.has_value() && each.depth < *nearest)
                break;
            if (each.meaning.standing == Standing::Sure)
                nearest = each.depth;
            result.add(std::move(each.meaning));
        }
        // Of those that may be in any block the one that is declared last is the likeliest.
        auto const lineOf = [](Meaning const& meaning) {
            return saidNumber(meaning.enumeration.value_or(meaning.entry), At::DeclLine).value_or(0);
        };
        std::ranges::stable_sort(result.meanings, [&](Meaning const& left, Meaning const& right) {
            auto const isLeftOut = [](Meaning const& each) {
                return each.reason == LeftOut;
            };
            if (isLeftOut(left) != isLeftOut(right))
                return isLeftOut(right);
            return lineOf(left) > lineOf(right);
        });
        return result;
    }

    Found Search::inFunction(Level const& level)
    {
        auto result = Found { .extent = SearchExtent::Whole };
        auto const all = everythingIn(*level.entry, &_meter);
        if (all.extent == SearchExtent::Partly)
            result.miss("the function around this one cannot be read to its end");
        // What is declared behind the type or the function in it is not what that means.
        auto const lineOf = [](dwarf::Entry const& entry) {
            return saidNumber(entry, At::DeclLine);
        };
        auto const end = lineOf(*level.inner);
        auto const isBehind = [&](dwarf::Entry const& entry) {
            auto const line = lineOf(entry);
            return end.has_value() && line.has_value() && *line > *end;
        };
        auto const addVariable = [&](dwarf::Entry const& variable) {
            if (!mayRead() || nameOf(declarationOf(variable)) != _wanted || isBehind(variable))
                return;
            auto const isOutside = needsNoFrame(variable);
            result.add({ .kind = isOutside ? Kind::Outside : Kind::OfAnotherFrame,
                         .entry = variable,
                         .reason = std::string { isOutside ? BlockUnknown : OtherFrame } });
            if (!isOutside)
                result.miss(OtherFrame);
        };
        for (auto const& variable: all.locals)
            addVariable(variable);
        for (auto const& argument: all.arguments)
            addVariable(argument);
        for (auto const& other: all.others)
        {
            if (!mayRead())
                break;
            if (isBehind(other.entry))
                continue;
            if (other.entry.tag() == Tag::Variable)
                addVariable(other.entry);
            else
                result.merge(meantByOther(other));
        }
        return result;
    }

    void Search::searchType(ReachedType const& type,
                            std::optional<std::vector<std::string>> const& object,
                            std::set<uint64_t>& seen,
                            uint32_t& share,
                            Found& result)
    {
        auto const known = _types.of(type.entry, type.origin);
        auto const& actual = known.actual;
        if (!actual.has_value() || known.kind == TypeKind::Incomplete || seen.size() > Types::MostStructures)
        {
            auto const why = reasonOf(known.whyIncomplete);
            result.miss(std::format("it may be a member of `{}`, whose members are not known{}{}",
                                    _sources->names.get().typeName(type.entry),
                                    why.empty() ? "" : ": ",
                                    why));
            return;
        }
        // One met again was searched before.
        if (!seen.insert(actual->offset()).second)
            return;
        auto body = Body { .found = { .extent = SearchExtent::Whole } };
        searchBody({ *actual, known.origin }, object, seen, share, body);
        // A unit that only declares a type still describes the types in it that it uses, and only it may do
        // so.
        if (known.declaration.has_value() && body.found.meanings.empty())
            searchBody({ *known.declaration, type.origin }, object, seen, share, body);
        // The bases are further out than the type.
        auto const isSure = std::ranges::contains(body.found.meanings, Standing::Sure, &Meaning::standing);
        result.merge(std::move(body.found));
        if (isSure)
            return;
        for (auto const& base: body.bases)
        {
            auto const its = typeOf(base.entry);
            if (its.has_value() && its->has_value())
                searchType({ **its, base.origin }, object, seen, share, result);
            else
                result.miss("a base cannot be read");
        }
        // A base that depends on another parameter does not hide it, but any other one does: where a base has
        // the name, too, both may be meant.
        if (body.parameter.has_value())
            addTemplateParameter({ *body.parameter, known.origin }, result);
    }

    void Search::searchBody(ReachedType const& reached,
                            std::optional<std::vector<std::string>> const& object,
                            std::set<uint64_t>& seen,
                            uint32_t& share,
                            Body& to)
    {
        auto const& [type, origin] = reached;
        auto& [here, bases, parameter] = to;
        auto const root = type.unit().entryAt(type.offset());
        auto entry = root.and_then([](dwarf::Entry const& found) { return found.next(); });
        // An enumeration whose enumerators are named without it.
        auto enumeration = std::optional<dwarf::Entry> {};
        while (entry.has_value() && entry->has_value() && share > 0 && mayRead())
        {
            --share;
            auto const& current = **entry;
            constexpr auto OfTheType = 2;
            if (current.depth() == OfTheType)
            {
                auto const tag = current.tag();
                auto const name = nameOf(current);
                enumeration.reset();
                if (tag == Tag::EnumerationType && !hasFlag(current, At::EnumClass))
                    enumeration = current;
                auto const isData = tag == Tag::Member || tag == Tag::Variable;
                auto const isStatic = isData
                                      && (tag == Tag::Variable || hasFlag(current, At::Declaration)
                                          || hasFlag(current, At::External));
                if (tag == Tag::Inheritance)
                    bases.emplace_back(current, origin);
                else if (tag == Tag::Member && name.empty() && !isStatic)
                {
                    // The members of one without a name are those of what it is in.
                    if (auto const unnamed = _types.typeOf(current, origin); unnamed.actual.has_value())
                        searchType({ *unnamed.actual, unnamed.origin }, object, seen, share, here);
                    else
                        here.miss("a member without a name cannot be read");
                }
                else if (tag == Tag::ImportedDeclaration)
                    here.merge(meantBy(current, Standing::Sure, {}, origin));
                else if (name == _wanted && isStatic)
                    addStatic({ current, origin }, here);
                else if (name == _wanted && isData)
                    here.add({ .kind = Kind::Member,
                               .entry = current,
                               .standing = Standing::Sure,
                               .object = object });
                else if (name == _wanted && tag == Tag::Subprogram)
                    here.add({ .kind = Kind::NoValue, .entry = current, .standing = Standing::Sure });
                else if (name == _wanted && isTemplateParameter(tag))
                    parameter = current;
                else if (name == _wanted && !isTypeName(tag))
                    here.miss(UnknownKind);
                else if (name == _wanted && !_isInC)
                    here.add({ .kind = Kind::NoValue,
                               .entry = current,
                               .reason = "a type in a type has this name, too" });
            }
            else if (enumeration.has_value() && current.tag() == Tag::Enumerator
                     && nameOf(current) == _wanted)
                here.add({ .kind = Kind::Enumerator,
                           .entry = current,
                           .enumeration = enumeration,
                           .origin = origin,
                           .standing = Standing::Sure });
            entry = current.next();
        }
        if (!entry.has_value() || entry->has_value())
            here.miss(std::format("it may be a member of `{}`, whose members are not all read",
                                  _sources->names.get().typeName(type)));
    }

    Found Search::inType(ReachedType const& type, std::optional<std::vector<std::string>> const& object)
    {
        auto result = Found { .extent = SearchExtent::Whole };
        auto seen = std::set<uint64_t> {};
        auto share = Types::MostEntries;
        searchType(type, object, seen, share, result);
        return result;
    }

    Found Search::inUnit(dwarf::Unit const& unit, std::span<std::string_view const> path)
    {
        auto result = Found { .extent = SearchExtent::Whole };
        auto& names = _sources->names.get();
        auto const index = indexOf(unit);
        auto const places = names.valuesNamed(unit, _wanted, &_meter);
        if (index == nullptr || places.extent == SearchExtent::Partly)
            result.miss(index == nullptr ? NotIndexed : TooMany);
        if (index == nullptr)
            return result;
        for (auto const place: index->others())
        {
            if (!mayRead())
                break;
            if (auto const entry = read(unit.entryAt(place)); entry.has_value() && nameOf(*entry) == _wanted)
                if (auto const around = pathAround(*entry);
                    !around.function.has_value() && std::ranges::equal(around.names, path))
                    result.miss(UnknownKind);
        }
        for (auto const at: std::views::iota(std::size_t { 0 }, places.places.size() / 2))
        {
            if (!mayRead())
                break;
            auto const entry = read(unit.entryAt(places.places[2 * at]));
            auto const enumerationPlace = places.places[(2 * at) + 1];
            if (!entry.has_value())
                continue;
            auto const enumeration =
                enumerationPlace != 0 ? read(unit.entryAt(enumerationPlace)) : std::nullopt;
            if (enumeration.has_value() && hasFlag(*enumeration, At::EnumClass))
                continue;
            auto const around = pathAround(enumeration.value_or(*entry));
            if (around.function.has_value() || !std::ranges::equal(around.names, path))
                continue;
            auto meaning = Meaning { .kind = enumeration.has_value() ? Kind::Enumerator : Kind::Outside,
                                     .entry = *entry,
                                     .enumeration = enumeration,
                                     .standing = Standing::Sure };
            if (&unit == _unit)
            {
                // A member may stand behind its use, unlike all else.
                if (around.isNamespace())
                    meaning.standing = standingOf(enumeration.value_or(*entry));
                if (meaning.standing == Standing::Maybe)
                    meaning.reason = "it may be declared behind the function, and there is another one";
                result.add(std::move(meaning));
                continue;
            }
            auto const isShared =
                !around.isInternal
                && (hasFlag(declarationOf(*entry), At::External) || hasFlag(*entry, At::External));
            if (enumeration.has_value())
            {
                meaning.standing = Standing::Maybe;
                meaning.reason = "it is of another source file, which this one need not know";
                result.miss(meaning.reason);
            }
            else if (!isShared)
            {
                result.miss("another source file has one of this name for itself");
                continue;
            }
            result.add(std::move(meaning));
        }
        return result;
    }

    Found Search::inOtherUnits(std::span<std::string_view const> path)
    {
        auto result = Found { .extent = SearchExtent::Whole };
        auto const& info = _sources->info.get();
        if (_sources->allUnits == nullptr || *_sources->allUnits == nullptr)
        {
            if (info.units().size() > 1)
                result.miss(OneUnitOnly);
            return result;
        }
        auto written = std::string {};
        for (auto const name: path)
            written += std::format("::{}", name);
        auto const all = inAllUnits(QualifiedName { std::format("{}::{}", written, _wanted) });
        if (!all.missed.empty())
            result.miss(all.missed);
        if (all.values.size() > Names::MostOfAName || all.functions.size() > Names::MostOfAName)
            result.miss(TooMany);
        auto units = std::vector<dwarf::Unit const*> {};
        for (auto const place: all.values | std::views::take(Names::MostOfAName))
            if (auto const entry = read(info.entryAt(place));
                entry.has_value() && &entry->unit() != _unit && !std::ranges::contains(units, &entry->unit()))
                units.push_back(&entry->unit());
        auto known = std::set<uint64_t> {}; // Where the variables are that were found.
        for (auto const* const unit: units)
        {
            if (!mayRead())
                break;
            auto there = inUnit(*unit, path);
            // Several units may define one variable, such as an inline one.
            auto const& addressOf = _sources->addressOf;
            std::erase_if(there.meanings, [&](Meaning const& meaning) {
                auto const address = addressOf != nullptr ? addressOf(meaning.entry) : std::nullopt;
                return address.has_value() && known.contains(*address);
            });
            if (addressOf != nullptr)
                for (auto const& meaning: there.meanings)
                    if (auto const address = addressOf(meaning.entry))
                        known.insert(*address);
            result.merge(std::move(there));
        }
        for (auto const place: all.functions | std::views::take(Names::MostOfAName))
        {
            if (!mayRead())
                break;
            auto const entry = read(info.entryAt(place));
            if (!entry.has_value() || entry->tag() != Tag::Subprogram)
                continue;
            auto const declared = declarationOf(*entry);
            auto const around = pathAround(declared);
            auto const isKnownHere =
                &entry->unit() == _unit || (hasFlag(declared, At::External) && !around.isInternal);
            if (nameOf(declared) == _wanted && isKnownHere && !around.function.has_value()
                && std::ranges::equal(around.names, path))
                result.add({ .kind = Kind::NoValue, .entry = declared, .standing = Standing::Sure });
        }
        return result;
    }

    Found Search::inNamespace(std::span<std::string_view const> path)
    {
        auto result = inUnit(*_unit, path);
        for (auto const& import: importsIn(path))
        {
            if (!mayRead())
                break;
            if (import.tag() == Tag::ImportedDeclaration)
                result.merge(meantBy(
                    import, standingOf(import), "the `using` that brings it may stand behind the function"));
        }
        if (!_isInC)
        {
            auto const types = _sources->names.get().typesNamed(*_unit, _wanted, &_meter);
            if (types.extent == SearchExtent::Partly)
                result.miss("there are too many types of this name");
            for (auto const place: types.places)
                if (auto const type = ownEntry(place); type.has_value() && nameOf(*type) == _wanted)
                    if (auto const around = pathAround(*type);
                        around.isNamespace() && std::ranges::equal(around.names, path))
                        result.add({ .kind = Kind::NoValue,
                                     .entry = *type,
                                     .reason = "a type that is nearer has this name, too" });
        }
        // Where the function's own unit has it, no other one is asked.
        auto const isValue = [](Meaning const& meaning) {
            return meaning.kind != Kind::NoValue || meaning.standing == Standing::Sure;
        };
        if (std::ranges::none_of(result.meanings, isValue))
            result.merge(inOtherUnits(path));
        return result;
    }

    Found Search::inLevel(Level const& level)
    {
        switch (level.sort)
        {
            case Level::Sort::Frame: return inFrame();
            case Level::Sort::Function: return inFunction(level);
            case Level::Sort::Type:
                if (!level.entry.has_value())
                    return { .missed = "what `this` leads to is not known" };
                return inType({ *level.entry, level.origin }, level.object);
            case Level::Sort::Namespace: break;
        }
        auto result = inNamespace(level.path);
        for (auto const& directive: directives())
        {
            if (directive.depth != level.path.size())
                continue;
            if (!mayRead())
                break;
            auto brought = inNamespace(directive.path);
            for (auto& meaning: brought.meanings)
                if (directive.standing == Standing::Maybe && meaning.standing == Standing::Sure)
                {
                    meaning.standing = Standing::Maybe;
                    meaning.reason = "a `using namespace` that brings it may not count here";
                }
            result.merge(std::move(brought));
        }
        return result;
    }

    std::vector<ReachedType> Search::withBases(ReachedType const& type, Found& searched)
    {
        auto result = std::vector<ReachedType> {};
        auto seen = std::set<uint64_t> {};
        auto next = std::vector { type };
        auto share = Types::MostEntries;
        while (!next.empty())
        {
            if (!mayRead())
                break;
            auto const reached = next.front();
            auto const actual = _types.of(reached.entry, reached.origin);
            next.erase(next.begin());
            if (!actual.actual.has_value() || !seen.insert(actual.actual->offset()).second)
                continue;
            // It may describe types in it that the other unit does not, and leads to what that one has.
            if (actual.declaration.has_value())
                result.emplace_back(*actual.declaration, reached.origin);
            // One that another unit describes and that was refused may be another type, with all that is in
            // it.
            if (actual.kind != TypeKind::Incomplete || reached.origin == Origin::OfTheUnit)
                result.emplace_back(*actual.actual, actual.origin);
            if (actual.kind == TypeKind::Enumeration)
                continue;
            auto const list = _types.membersOf(actual, share);
            if (actual.kind != TypeKind::Structure || list->extent == MemberList::Extent::Cut
                || seen.size() > Types::MostStructures)
            {
                searched.miss("the bases of a type are not known");
                break;
            }
            for (auto const place: list->places)
                if (auto const entry = actual.actual->unit().entryAt(place);
                    entry.has_value() && entry->tag() == Tag::Inheritance)
                    if (auto const base = typeOf(*entry); base.has_value() && base->has_value())
                        next.emplace_back(**base, actual.origin);
        }
        return result;
    }

    std::optional<Scoped> Search::scopedOf(ReachedType const& reached)
    {
        auto const& [entry, origin] = reached;
        if (entry.tag() == Tag::Namespace)
            return Scoped { .path = pathOf(entry).names };
        auto const known = entry.tag() == Tag::TemplateTypeParameter ? _types.typeOf(entry, origin)
                                                                     : _types.of(entry, origin);
        auto const type = known.declaration.has_value() ? known.declaration : known.actual;
        if (!type.has_value() || !isScope(type->tag()))
            return std::nullopt;
        return Scoped { .path = pathOf(*type).names,
                        .type =
                            ReachedType { *type, known.declaration.has_value() ? origin : known.origin } };
    }

    FoundScopes Search::scopesOf(FrameVariables const& all, std::string_view part)
    {
        auto result = FoundScopes { .searched = { .extent = SearchExtent::Whole } };
        if (all.extent == SearchExtent::Partly)
            result.searched.miss("a function cannot be read to its end");
        for (auto const& other: all.others)
        {
            if (!mayRead())
                break;
            auto const isImport = other.entry.tag() == Tag::ImportedDeclaration;
            auto const target = isImport ? targetOf(other.entry) : std::optional { other.entry };
            auto const name = isImport ? nameOfImport(other.entry, target) : nameOf(other.entry);
            if (other.entry.tag() == Tag::Variable || !target.has_value() || !isCalled(name, part)
                || declaredWhere(*_frame, other.entry) == DeclaredWhere::Behind)
                continue;
            if (auto scoped = scopedOf({ *target, Origin::OfTheUnit }))
                result.add(*std::move(scoped));
            else
                result.searched.miss("what this name is in is a parameter of a template, or no type");
            if (other.inBlock == InBlock::Unknown)
                result.reason = BlockUnknown;
        }
        return result;
    }

    FoundScopes Search::scopesInType(ReachedType const& type, std::string_view part)
    {
        auto result = FoundScopes { .searched = { .extent = SearchExtent::Whole } };
        auto const around = withBases(type, result.searched);
        auto const add = [&result, this](dwarf::Entry const& entry, Origin origin) {
            if (auto scoped = scopedOf({ entry, origin }))
                result.add(*std::move(scoped));
        };
        auto& names = _sources->names.get();
        for (auto const& [each, origin]: around)
        {
            if (!mayRead())
                break;
            // Before the names of the unit are searched, which needs it, too, and would count it.
            auto const index = indexOf(each.unit());
            auto const named = names.typesNamed(each.unit(), part, &_meter);
            if (named.extent == SearchExtent::Partly)
                result.searched.miss("there are too many types of this name");
            for (auto const place: named.places)
            {
                auto const entry = read(each.unit().entryAt(place));
                auto const scope =
                    entry.has_value() && index != nullptr ? index->scopeOf(*entry) : std::nullopt;
                if (scope.has_value() && scope->offset() == each.offset())
                    add(*entry, origin);
            }
            // The name of a type is known in it.
            if (result.scopes.empty() && isCalled(nameOf(each), part))
                add(each, origin);
            if (result.scopes.empty())
            {
                auto const parameters = templateParametersOf(each, &_meter);
                if (parameters.extent == SearchExtent::Partly)
                    result.searched.miss("the parameters of a template cannot be read to their end");
                for (auto const& parameter: parameters.entries)
                    if (nameOf(parameter) == part)
                        add(parameter, origin);
            }
            if (!result.scopes.empty())
                break;
        }
        return result;
    }

    FoundScopes Search::scopesInNamespace(std::span<std::string_view const> path, std::string_view part)
    {
        auto result = FoundScopes { .searched = { .extent = SearchExtent::Whole } };
        auto const add = [&result](std::optional<Scoped> scoped) {
            if (scoped.has_value())
                result.addOnce(*std::move(scoped));
        };
        auto const isIn = [&](dwarf::Entry const& entry) {
            auto const around = pathAround(entry);
            return around.isNamespace() && std::ranges::equal(around.names, path);
        };
        if (part == AnonymousNamespace)
            add(Scoped { .path = { path.begin(), path.end() } });
        for (auto const place: _index->namespaces())
        {
            if (!mayRead())
                break;
            if (auto const entry = ownEntry(place);
                entry.has_value() && nameOf(*entry) == part && isIn(*entry))
                add(scopedOf({ *entry, Origin::OfTheUnit }));
        }
        auto const named = _sources->names.get().typesNamed(*_unit, part, &_meter);
        if (named.extent == SearchExtent::Partly)
            result.searched.miss("there are too many types of this name");
        for (auto const place: named.places)
            if (auto const entry = ownEntry(place); entry.has_value() && isIn(*entry))
                add(scopedOf({ *entry, Origin::OfTheUnit }));
        for (auto const& import: importsIn(path))
        {
            if (!mayRead())
                break;
            if (import.tag() != Tag::ImportedDeclaration)
                continue;
            auto const target = targetOf(import);
            if (target.has_value() && isCalled(nameOfImport(import, target), part))
                add(scopedOf({ *target, Origin::OfTheUnit }));
        }
        // Another unit may know a namespace or a type that this one does not mention.
        if (result.scopes.empty())
            addScopesOfOtherUnits(path, part, result);
        return result;
    }

    void Search::addScopesOfOtherUnits(std::span<std::string_view const> path,
                                       std::string_view part,
                                       FoundScopes& result)
    {
        auto const& info = _sources->info.get();
        if (_sources->allUnits == nullptr || *_sources->allUnits == nullptr)
        {
            if (info.units().size() > 1)
                result.searched.miss(OneUnitOnly);
            return;
        }
        auto const all = inAllUnits(QualifiedName { _wanted });
        if (!all.missed.empty() || all.values.size() > Names::MostOfAName)
            result.searched.miss(all.missed.empty() ? TooMany : std::string_view { all.missed });
        auto longer = std::vector<std::string_view> { path.begin(), path.end() };
        longer.push_back(part);
        for (auto const place: all.values | std::views::take(Names::MostOfAName))
        {
            if (!mayRead())
                break;
            if (auto const entry = read(info.entryAt(place)); entry.has_value() && &entry->unit() != _unit)
                if (auto const around = pathAround(*entry); !around.function.has_value())
                {
                    if (startsWith(around.names, longer))
                        result.addOnce(Scoped { .path = longer });
                    // An inline namespace: what is in it counts as in the one around it.
                    else if (startsWith(around.written, longer))
                        result.addOnce(Scoped { .path = { path.begin(), path.end() } });
                }
        }
    }

    FoundScopes Search::scopesIn(Level const& level, std::string_view part)
    {
        switch (level.sort)
        {
            case Level::Sort::Frame: return scopesOf(_own, part);
            case Level::Sort::Function: return scopesOf(everythingIn(*level.entry, &_meter), part);
            case Level::Sort::Type:
                return level.entry.has_value() ? scopesInType({ *level.entry, level.origin }, part)
                                               : FoundScopes {};
            case Level::Sort::Namespace: break;
        }
        auto result = scopesInNamespace(level.path, part);
        for (auto const& directive: directives())
        {
            if (directive.depth != level.path.size())
                continue;
            if (!mayRead())
                break;
            auto brought = scopesInNamespace(directive.path, part);
            if (!brought.scopes.empty() && directive.standing == Standing::Maybe)
                result.reason = "a `using namespace` that brings it may not count here";
            result.searched.merge(std::move(brought.searched));
            std::ranges::move(brought.scopes, std::back_inserter(result.scopes));
        }
        return result;
    }

    FoundScopes Search::scopesOfName()
    {
        auto const said = std::span { _name->parts() }.first(_name->parts().size() - 1);
        auto result = FoundScopes { .searched = { .extent = SearchExtent::Whole } };
        if (_name->isFromTheRoot())
            result.scopes.push_back({});
        else
            for (auto const& level: _levels)
            {
                auto here = scopesIn(level, said.front());
                result.searched.merge(std::move(here.searched));
                if (here.scopes.empty())
                    continue;
                if (!result.scopes.empty())
                {
                    result.searched.miss(result.reason);
                    break;
                }
                result.scopes = std::move(here.scopes);
                result.reason = std::move(here.reason);
                if (result.reason.empty())
                    break;
            }
        for (auto const& part: said.subspan(_name->isFromTheRoot() ? 0 : 1))
        {
            auto const around = std::exchange(result.scopes, {});
            for (auto const& each: around)
            {
                if (!mayRead())
                    break;
                auto inside = each.type.has_value() ? scopesInType(*each.type, part)
                                                    : scopesInNamespace(each.path, part);
                result.searched.merge(std::move(inside.searched));
                std::ranges::move(inside.scopes, std::back_inserter(result.scopes));
            }
        }
        return result;
    }

    Found Search::inScoped(Scoped const& scoped)
    {
        if (!scoped.type.has_value())
        {
            auto result = inNamespace(scoped.path);
            // What stands in another namespace by `using namespace` alone is named by both.
            if (result.meanings.empty())
                if (std::ranges::contains(importsIn(scoped.path), Tag::ImportedModule, &dwarf::Entry::tag))
                    result.miss("a namespace that `using namespace` brings was not searched");
            return result;
        }
        if (scoped.type->entry.tag() != Tag::EnumerationType)
            return inType(*scoped.type, std::nullopt);
        auto result = Found { .extent = SearchExtent::Whole };
        auto const enumeration = _types.of(scoped.type->entry, scoped.type->origin);
        if (enumeration.kind == TypeKind::Incomplete)
        {
            auto const why = reasonOf(enumeration.whyIncomplete);
            result.miss(std::format("the enumerators of `{}` are not known{}{}",
                                    _sources->names.get().typeName(scoped.type->entry),
                                    why.empty() ? "" : ": ",
                                    why));
        }
        else
            addEnumerators({ *enumeration.actual, enumeration.origin }, Standing::Sure, {}, result);
        return result;
    }

    std::optional<Meaning> Search::fartherOff()
    {
        if (_index == nullptr || _name->isFromTheRoot())
            return std::nullopt;
        auto const said = std::span { _name->parts() }.first(_name->parts().size() - 1);
        auto const places = _sources->names.get().valuesNamed(*_unit, _wanted, &_meter).places;
        for (auto const at: std::views::iota(std::size_t { 0 }, places.size() / 2))
        {
            if (!mayRead())
                break;
            auto const entry = ownEntry(places[2 * at]);
            auto const enumeration = ownEntry(places[(2 * at) + 1]);
            if (!entry.has_value())
                continue;
            auto around = pathAround(enumeration.value_or(*entry));
            auto isLeftOut = false; // Whether the name says the enumeration.
            if (enumeration.has_value() && !said.empty() && nameOf(*enumeration) == said.back())
            {
                around.names.push_back(nameOf(*enumeration));
                ++around.types;
            }
            else
                isLeftOut = enumeration.has_value() && hasFlag(*enumeration, At::EnumClass);
            // A `using` brings no more than a member of a namespace.
            auto const isInType = around.types > said.size();
            if (isLeftOut || isInType || around.function.has_value() || around.names.size() < said.size())
                continue;
            auto const last = std::span { around.names }.last(said.size());
            if (std::ranges::equal(last, said, isCalled))
                return Meaning { .kind = enumeration.has_value() ? Kind::Enumerator : Kind::Outside,
                                 .entry = *entry,
                                 .enumeration = enumeration };
        }
        return std::nullopt;
    }

    void Search::take(Found found)
    {
        if (found.extent == SearchExtent::Partly && _doubt.empty())
            _doubt = found.missed.empty() ? std::string { "not all that is nearer was searched" }
                                          : std::move(found.missed);
        std::ranges::move(found.meanings, std::back_inserter(_met));
    }

    NameAnswer Search::answer()
    {
        auto result = found();
        // Whatever was lost may have been nearer. Some walks end by the budget without a word of it.
        if (_meter.left() == 0)
            result.doubt = NotIndexed;
        else if (result.doubt.empty())
            result.doubt = std::move(_lost);
        return result;
    }

    NameAnswer Search::found()
    {
        if (_wanted.empty() || _name->parameters() == Parameters::Given)
            return {};
        if (_name->parts().size() == 1 && !_name->isFromTheRoot())
        {
            for (auto const& level: _levels)
            {
                take(inLevel(level));
                if (std::ranges::contains(_met, Standing::Sure, &Meaning::standing))
                    break;
            }
            if (_index == nullptr && !std::ranges::contains(_met, Standing::Sure, &Meaning::standing))
                take({ .missed = std::string { NotIndexed } });
        }
        else if (_index == nullptr)
            take({ .missed = std::string { NotIndexed } });
        else
        {
            auto scopes = scopesOfName();
            take(std::move(scopes.searched));
            for (auto const& scoped: scopes.scopes)
                take(inScoped(scoped));
        }

        // What is no value hides one that is further out, if it surely is nearer.
        auto const isValue = [](Meaning const& each) {
            return each.kind != Kind::NoValue;
        };
        auto const isLikely = [](Meaning const& each) {
            return each.reason != LeftOut;
        };
        auto const nearest = std::ranges::find_if(_met, [&](Meaning const& each) {
            return isLikely(each) && (isValue(each) || each.standing == Standing::Sure);
        });
        auto const best = nearest != _met.end() ? nearest : std::ranges::find_if(_met, isValue);
        if (best == _met.end())
        {
            if (auto farther = fartherOff())
            {
                auto name = farther->enumeration.has_value()
                                ? std::format("{}::{}",
                                              _sources->names.get().typeName(farther->enumeration),
                                              nameOf(farther->entry))
                                : _sources->names.get().variableName(farther->entry);
                return { .meaning = std::move(farther),
                         .doubt =
                             _doubt.empty()
                                 ? std::format("it is `{}`, which is not in what the function is in", name)
                                 : std::move(_doubt) };
            }
            return { .meaning = std::move(_notYet), .doubt = std::move(_doubt) };
        }
        // Of several any may be meant; whichever function or type it is makes no difference.
        if (_met.size() > 1 && _doubt.empty() && std::ranges::any_of(_met, isValue))
        {
            auto const unsure = std::ranges::find(_met, Standing::Maybe, &Meaning::standing);
            _doubt =
                unsure != _met.end() && !unsure->reason.empty()
                    ? unsure->reason
                    : std::format("there are {} of this name, and nothing tells which is meant", _met.size());
        }
        if (!isValue(*best))
            return { .doubt = std::move(_doubt) };
        return { .meaning = std::move(*best), .doubt = std::move(_doubt) };
    }

} // namespace

NameAnswer findName(NameSources const& sources, FrameView const& frame, QualifiedName const& name)
{
    return Search { sources, frame, name }.answer();
}

} // namespace isoline::symbols::detail
