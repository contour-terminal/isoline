// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Console.hpp>
#include <isoline/dap/detail/FrameNames.hpp>
#include <isoline/dap/detail/Naming.hpp>
#include <isoline/dap/detail/References.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::dap::detail
{

/// The frames of the stop that is shown.
class IStoppedFrames
{
  public:
    virtual ~IStoppedFrames() = default;

    /// The views of one of them.
    /// @param place Its place in the stack the client was shown, from 0.
    /// @return They, the program's first where its source is known; none for a frame of the host.
    [[nodiscard]] virtual std::vector<FrameView> views(std::size_t place) = 0;

    /// The protocol's `memoryReference` of a byte of the memory that a frame's variables are in.
    /// @param place The frame's place, of one that has views.
    /// @param address The byte.
    /// @return It; nothing where a reference cannot say it.
    [[nodiscard]] virtual std::optional<std::string> memoryReference(std::size_t place, uint64_t address) = 0;

    /// Why the variables of a frame cannot be changed.
    /// @param place The frame's place.
    /// @return For a person; nothing where they can.
    [[nodiscard]] virtual std::optional<std::string> whyReadOnly(std::size_t place) = 0;
};

/// Knows what the client wants no more.
class IRequestWatch
{
  public:
    virtual ~IRequestWatch() = default;

    /// Whether the client cancelled a request while it is answered, or leaves and needs no answer.
    /// @param seq The request's number.
    [[nodiscard]] virtual bool isCancelled(int64_t seq) = 0;

    /// Whether the client leaves and needs nothing more: isCancelled() without a request, as while a
    /// breakpoint's condition is judged.
    [[nodiscard]] virtual bool isClientGone() = 0;
};

/// Shows the scopes and variables of a stop, page by page, and keeps what the client may open next.
///
/// It is told when the stop is over. A value it holds is used until then or the next write to the guest,
/// whichever comes first (symbols::Value).
class Variables
{
  public:
    /// @param frames The frames of the stop; must outlive it.
    /// @param watch What knows of cancelled requests; must outlive it.
    /// @param limits What an answer may cost, and how much may be kept.
    /// @param client What the client can do.
    Variables(IStoppedFrames& frames,
              IRequestWatch& watch,
              Limits const& limits,
              ClientFeatures const& client);

    /// Answers `scopes`.
    /// @param place The frame's place in the stack, as for IStoppedFrames::views().
    [[nodiscard]] Answer scopes(std::size_t place);

    /// Answers `evaluate`: an expression, or a command of the debug console (Console.hpp).
    /// @param place As for scopes().
    /// @param request The request.
    [[nodiscard]] Answer evaluate(std::size_t place, Request const& request);

    /// Answers `variables`.
    [[nodiscard]] Answer variables(Request const& request);

    /// Answers `setVariable`: changes a variable the client was shown.
    [[nodiscard]] Answer setVariable(Request const& request);

    /// The guest was written to, or is about to be: no value that was read may be used any more. What the
    /// client has opened is read again when it asks for it.
    /// @return What to tell the client: that its variables are out of date, if it takes that.
    [[nodiscard]] std::vector<json::Object> changed();

    /// The stop is over: what was kept is stale.
    void resumed() noexcept
    {
        _references.clear();
        _scopes.clear();
        _expressions.clear();
        _numbers.clear();
    }

  private:
    /// A scope of a frame.
    struct ScopeView
    {
        FrameView frame;      ///< The frame.
        symbols::Scope scope; ///< The scope.
    };

    /// A scope as the client was shown it. Its place among the frame's scopes says nothing at the next
    /// request, and the program and the machine may call one the same.
    struct SentScope
    {
        FrameView::Level level = FrameView::Level::Program; ///< Whose it is.
        symbols::Scope scope {};                            ///< The scope.

        [[nodiscard]] bool operator==(SentScope const&) const = default;
    };

    /// What has children: they are looked for by their numbers from Container::first on.
    struct Container
    {
        std::variant<ScopeView, symbols::Value> view; ///< What the children are in.
        int64_t reference = 0;                        ///< Its reference, which the children's ways begin at.
        std::size_t frame = 0;                        ///< The place of the frame it is of.
        uint64_t first = 0;                           ///< The child that is the client's first.
    };

    /// Which children a client asks for.
    struct Page
    {
        /// Of a value that is told to have indexed children, which of them.
        enum class Filter : uint8_t
        {
            All,
            Indexed, ///< Its children, without what the server adds to them.
            Named,   ///< What the server adds.
        };

        Filter filter = Filter::All;      ///< Which.
        uint64_t start = 0;               ///< The first, from the container's first one on.
        std::optional<uint64_t> count {}; ///< How many; nothing where the client leaves it to the server.
    };

    /// What can go wrong with a page.
    template <typename T>
    using Expected = std::expected<T, RequestError>;

    /// The arguments of `variables`.
    [[nodiscard]] Expected<Page> pageOf(Request const& request) const;

    /// The children of a page as the client is shown them, with `[more]` or `[end]` behind them.
    /// @param container What they are in.
    /// @param page Which of them.
    /// @param count How many there are, where that is known.
    /// @param request The request that asks for them.
    [[nodiscard]] Expected<json::Array> childrenShown(Container const& container,
                                                      Page const& page,
                                                      symbols::ChildCount count,
                                                      Request const& request);

    /// What the children of a reference are in.
    [[nodiscard]] Expected<Container> containerOf(int64_t reference);

    /// The value a reference leads to, read again where it was dropped.
    ///
    /// Precondition: the reference is live, and of a value.
    [[nodiscard]] Expected<symbols::Value> valueOf(int64_t reference);

    /// Reads one value from where it is in.
    /// @param origin The way to it.
    /// @param parent The value it is in, if that is no scope.
    [[nodiscard]] Expected<symbols::Value> read(Origin const& origin, symbols::Value const* parent);

    /// The place of the frame that a reference's way begins in.
    ///
    /// Precondition: the reference is live.
    [[nodiscard]] std::size_t frameOf(int64_t reference) const;

    /// The scopes of a frame in the order they are shown in: those of each view behind another.
    [[nodiscard]] std::vector<ScopeView> scopesOf(std::size_t place);

    /// Evaluates an expression in a frame, with the names of lookupIn().
    /// @param isGivenUp Whether nobody waits for the result any more: then it is Cancelled.
    [[nodiscard]] Expected<symbols::ExpressionResult> evaluated(symbols::Expression const& expression,
                                                                std::size_t place,
                                                                std::function<bool()> isGivenUp);

    /// What the client is told an expression is.
    /// @param line What the person asks for: anything but help.
    /// @param place The frame's place.
    /// @param request The request that asks for it.
    [[nodiscard]] Expected<json::Object> resultOf(ConsoleLine const& line,
                                                  std::size_t place,
                                                  Request const& request);

    /// The way to what an expression leads to in a frame, which is kept to be evaluated again.
    [[nodiscard]] Expected<Origin> originOf(symbols::Expression const& expression, std::size_t place);

    /// The number of a scope for Origin::index: the same each time, wherever it stands among the others.
    [[nodiscard]] uint64_t numberOf(std::size_t place, ScopeView const& view);

    /// The scope a reference leads to.
    /// @return It; an error where the frame has it no more. A source may lose one between two requests, as
    ///         where what it knows of a unit has no room any more (symbols::SymbolOptions::memoryBudget).
    [[nodiscard]] Expected<ScopeView> scopeOf(Origin const& origin);

    /// The child that a client names.
    /// @param container What it is in.
    /// @param shown The name it was shown by.
    [[nodiscard]] Expected<SentChild> childNamed(Container const& container, std::string_view shown) const;

    /// The child as it is now.
    /// @param container What it is in.
    /// @param sent What the client was shown.
    /// @return It; an error where another one has its place.
    [[nodiscard]] Expected<symbols::Value> childAgain(Container const& container,
                                                      SentChild const& sent) const;

    /// Some children, as the source gives them at once.
    [[nodiscard]] static symbols::Children pageOf(Container const& container, uint64_t first, uint32_t count);

    /// Some children, as many pages of the source as they take.
    /// @param request The request that asks for them.
    /// @return They, or that the request was cancelled between two pages.
    [[nodiscard]] Expected<symbols::Children> childrenOf(Container const& container,
                                                         uint64_t first,
                                                         uint32_t count,
                                                         Request const& request);

    /// What expressions lead to the children of a container.
    /// @param request The request that asks for them, which must outlive it.
    [[nodiscard]] Naming namingOf(Container const& container, Request const& request);

    /// A child as the client is shown it.
    /// @param container What it is in.
    /// @param naming namingOf() it.
    /// @param index Its number there.
    /// @param value It.
    /// @param request The request that asks for it.
    /// @return It, or that the request was cancelled while its name was searched for.
    [[nodiscard]] Expected<json::Object> shown(Container const& container,
                                               Naming const& naming,
                                               uint64_t index,
                                               symbols::Value const& value,
                                               Request const& request);

    /// Adds what a value is to a client: its text, its type, and the reference of what is in it.
    /// @param shown What is said of it already, such as its name.
    /// @param origin The way to it.
    /// @param frame The place of the frame that begins in.
    [[nodiscard]] Expected<json::Object> described(json::Object shown,
                                                   Origin const& origin,
                                                   std::size_t frame,
                                                   symbols::Value const& value);

    /// The reference for a way, 0 where the session has used up all numbers: then values show without
    /// children, and _notes says so, once.
    [[nodiscard]] Expected<int64_t> referenceFor(Origin const& origin, std::optional<symbols::Value> value);

    /// Whether a client pages through the children of a value itself.
    [[nodiscard]] bool isPagedByClient(symbols::ChildCount count) const noexcept;

    /// The answer with @p body, or why there is none, with what is to be told beside it.
    [[nodiscard]] Answer answered(Expected<json::Object> body);

    /// Whether the client was told that there are no more references.
    enum class Told : uint8_t
    {
        No,
        Yes,
    };

    IStoppedFrames* _frames;                                  ///< The frames of the stop.
    IRequestWatch* _watch;                                    ///< What the client wants no more.
    Limits _limits;                                           ///< What an answer may cost.
    ClientFeatures _client;                                   ///< What the client can do.
    References _references;                                   ///< What the client may open.
    std::map<std::size_t, std::vector<SentScope>> _scopes {}; ///< By the frame's place and Origin::index.
    std::vector<symbols::Expression> _expressions {}; ///< Those the client has results of, by Origin::index.
    std::map<std::string, uint64_t, std::less<>> _numbers {}; ///< Their places there by their texts.
    Told _isFullTold = Told::No;         ///< Whether _notes had it that the session is full.
    std::vector<json::Object> _notes {}; ///< What to tell beside the answer in progress.
};

} // namespace isoline::dap::detail
