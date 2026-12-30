// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::validate
{
class ValidatedModule;
} // namespace isoline::validate

namespace isoline::debug
{
class CodeMap;
} // namespace isoline::debug

namespace isoline::api
{

class Engine;
class Store;
struct ComponentRuntimeAccess;

namespace testing
{
    struct ModuleAccess;
} // namespace testing

/// The type of a tag: the function type whose params are its exceptions' payload, and whose results
/// are empty.
struct TagType
{
    FuncType const* type; ///< The function type, inside the module that names the tag.
};

/// The type of what an import requires or an export provides, one alternative per binary::ExternKind.
///
/// Each alternative points into the module it describes, which an api::Module keeps alive: a
/// description costs the same whatever the size of the type it names. Concrete type indices inside a
/// FuncType, TableType or GlobalType index that module's type section.
using ExternType =
    std::variant<FuncType const*, TableType const*, MemoryType const*, GlobalType const*, TagType>;

/// One of a module's imports: what it names, and the type it requires.
///
/// The names and the type point into the module, valid as long as any copy of the api::Module that
/// gave it lives.
struct ImportDescription
{
    std::string_view module; ///< The name of the module it imports from.
    std::string_view name;   ///< The name of the entity within that module.
    ExternType type;         ///< The type it requires of the entity.
};

/// One of a module's exports: its name, and the type of the entity it names.
///
/// The name and the type point into the module, valid as long as any copy of the api::Module that
/// gave it lives.
struct ExportDescription
{
    std::string_view name; ///< The exported name.
    ExternType type;       ///< The type of the exported entity.
};

/// A module larger than LoadLimits::maxModuleBytes, refused before it was decoded.
struct ModuleTooLarge
{
    uint64_t bytes; ///< The module's size in bytes.
    uint64_t limit; ///< LoadLimits::maxModuleBytes, which it exceeds.

    /// Two refusals are equal when size and limit are.
    bool operator==(ModuleTooLarge const&) const = default;
};

/// The host ran out of memory while loading a module, or before a store changed (std::bad_alloc, or
/// std::length_error for a container asked past its max_size(), caught at the API boundary).
///
/// It says nothing about the module: neither malformed nor past a limit, it may load (or instantiate)
/// once memory is free. LoadLimits bound what loading may hold to a multiple of the module's size, so
/// a host that sees this is short of memory, not attacked by the module.
struct HostMemoryExhausted
{
    /// All such refusals are equal.
    bool operator==(HostMemoryExhausted const&) const = default;
};

/// Which of the interpreter's limits a module's lowering exceeded.
enum class CompileLimit : uint8_t
{
    /// The bytes lowering holds at once, LoadLimits::maxCompileBytes: raising it lifts the refusal.
    Budget = 0,
    FrameSlots, ///< The slots one frame may have, which the code's 32-bit slot operands address.
    CodeWords,  ///< The code words of one function, which the code's 32-bit branch targets reach.
};

/// The last CompileLimit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCompileLimit = CompileLimit::CodeWords;

/// One row of CompileLimitTable: a compile limit, the unit its requests and limits count in, and what it
/// bounds.
struct CompileLimitRow
{
    CompileLimit kind;     ///< The limit.
    std::string_view name; ///< How messages and the embedding guide name it.
    std::string_view unit; ///< What CompileLimitExceeded::requested and ::limit count.
    std::string_view rule; ///< What it bounds, and what lifts it.
};

/// Every compile limit, in CompileLimit's order: the one table the CLI's messages and the embedding guide's
/// generated block read.
inline constexpr auto CompileLimitTable = std::to_array<CompileLimitRow>({
    { .kind = CompileLimit::Budget,
      .name = "compile budget",
      .unit = "bytes",
      .rule = "what lowering a module holds at once, its code included; LoadLimits::maxCompileBytes, "
              "and raising it lifts the refusal" },
    { .kind = CompileLimit::FrameSlots,
      .name = "frame slots",
      .unit = "slots",
      .rule = "the slots of one function's frame, at most 2^32 - 1; only decode limits raised far past "
              "their defaults admit a function past it" },
    { .kind = CompileLimit::CodeWords,
      .name = "code words",
      .unit = "words",
      .rule = "the code words of one function, which 32-bit branch targets reach; only a body limit "
              "raised past a gigabyte admits a function past it" },
});

/// The row of @p kind.
/// @param kind A compile limit.
/// @return Its CompileLimitTable row.
[[nodiscard]] constexpr CompileLimitRow const& compileLimitRow(CompileLimit kind) noexcept
{
    return CompileLimitTable[static_cast<std::size_t>(kind)];
}

/// The codeIndex of a CompileLimitExceeded that came outside any function: lowering the module's own
/// records.
inline constexpr auto ModuleLevel = std::numeric_limits<uint32_t>::max();

/// A module the interpreter refused to lower: its code needs more than one of its limits allows.
struct CompileLimitExceeded
{
    /// The function lowering was refused at, by its index in the code section; ModuleLevel when the
    /// refusal came outside any function.
    uint32_t codeIndex = 0;
    uint64_t requested = 0; ///< What the refused reservation asked for, in its limit's unit.
    uint64_t limit = 0;     ///< What the limit allows, in its unit (compileLimitRow()).
    CompileLimit kind = CompileLimit::Budget; ///< Which limit.
    /// Two refusals are equal when function, request, limit and kind are.
    bool operator==(CompileLimitExceeded const&) const = default;
};

/// A module the compiled engine refused to compile, for a reason other than its compile budget (which is
/// CompileLimitExceeded) or the host's memory (HostMemoryExhausted): a feature the compiler defers to P5b
/// (UnsupportedFeature), or one of its own caps (CompileLimits, compiler::CompileErrorTable).
struct CompileRefused
{
    compiler::CompileError error; ///< Why, and where.

    /// Two refusals are equal when their errors are.
    bool operator==(CompileRefused const&) const = default;
};

/// Why an engine cannot run code on this host, as configured.
enum class EngineUnavailableReason : uint8_t
{
    /// No compiled backend generates code for this host's architecture (compiler::machine::targetRows()).
    NoBackendForHost,
    /// The compiled engine was given no CPU features (EngineConfig::cpuFeatures): the embedder names them,
    /// the engine never assumes them.
    CpuFeaturesNotGiven,
    /// The CPU the engine runs on lacks a feature EngineConfig::cpuFeatures names (EngineConfig::cpuProbe),
    /// so its code would meet an illegal instruction.
    MissingCpuFeatures,
    /// The system refused executable memory for the code (EngineConfig::codeMemory).
    CodeMemoryRefused,
    /// The host's compiled backend refused this host's target description (an operating-system ABI it has no
    /// host convention for).
    TargetRefused,
    /// The profiler output the engine asks for (EngineConfig::profilerOutput) cannot be written: the host has
    /// no profiler files (perf's are Linux's), or its sink refused a record.
    ProfilerUnavailable,
    /// The guard-page fault handler holds as many modules' code as it may (execution::FaultHandlerConfig::
    /// maxCodeRegions): a guard-mode engine's code with fault sites registers there before it runs.
    CodeRegistryFull,
    /// This build's float row does not pin the control register (HostFloatEnvironmentPinning::Portable: MSVC
    /// on arm64 until it has a row of its own): compiled code, which never writes it, would run under
    /// whatever the host left there. A build for several architectures at once (a universal macOS build) has
    /// the portable row too, but names no host architecture, so it is refused NoBackendForHost first.
    FloatEnvironmentUnpinned,
    /// A guard-mode engine (EngineConfig::guardPages) on a host whose compiled backend generates no
    /// guard-page code yet (compiler::machine::GuardPageOffer::Withheld): its compile would be refused.
    GuardPagesWithheld,
};

/// One row of EngineUnavailableTable: a reason, and how messages name it.
struct EngineUnavailableRow
{
    EngineUnavailableReason reason; ///< The reason, at its enumerator's index.
    std::string_view text;          ///< What a message says of it.
};

/// Every EngineUnavailableReason, in enumerator order.
inline constexpr auto EngineUnavailableTable = std::to_array<EngineUnavailableRow>({
    { .reason = EngineUnavailableReason::NoBackendForHost,
      .text = "no compiled backend generates code for this host" },
    { .reason = EngineUnavailableReason::CpuFeaturesNotGiven,
      .text = "the compiled engine was given no CPU features" },
    { .reason = EngineUnavailableReason::MissingCpuFeatures,
      .text = "the CPU lacks a feature the engine was given" },
    { .reason = EngineUnavailableReason::CodeMemoryRefused, .text = "the system refused executable memory" },
    { .reason = EngineUnavailableReason::TargetRefused,
      .text = "the compiled backend does not serve this host's target" },
    { .reason = EngineUnavailableReason::ProfilerUnavailable,
      .text = "the profiler output asked for cannot be written on this host" },
    { .reason = EngineUnavailableReason::CodeRegistryFull,
      .text = "the fault handler holds as many modules' code as it may" },
    { .reason = EngineUnavailableReason::FloatEnvironmentUnpinned,
      .text = "this build cannot pin the floating-point control register" },
    { .reason = EngineUnavailableReason::GuardPagesWithheld,
      .text = "the host's compiled backend generates no guard-page code" },
});

/// The last EngineUnavailableReason enumerator; it must name whichever enumerator is listed last above. The C
/// API's error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastEngineUnavailableReason = EngineUnavailableReason::GuardPagesWithheld;

static_assert(
    meta::firstMisplacedRow<LastEngineUnavailableReason>(EngineUnavailableTable,
                                                         &EngineUnavailableRow::reason)
        == meta::NoMisplacedRow,
    "EngineUnavailableTable must hold one row per EngineUnavailableReason, at the index of its enumerator");

/// The row of @p reason.
/// @param reason A reason.
/// @return Its EngineUnavailableTable row.
[[nodiscard]] constexpr EngineUnavailableRow const& engineUnavailableRow(
    EngineUnavailableReason reason) noexcept
{
    return EngineUnavailableTable[static_cast<std::size_t>(reason)];
}

/// A module the engine could compile but cannot run here: no fault of the module's, the same refusal for
/// every module until the configuration or the host changes.
struct EngineUnavailable
{
    EngineUnavailableReason reason = EngineUnavailableReason::NoBackendForHost; ///< Why.

    /// Two refusals are equal when their reasons are.
    bool operator==(EngineUnavailable const&) const = default;
};

/// Why precompiled code was refused (Engine::precompile(), Engine::loadPrecompiled(),
/// checkIdentityRunnableHere()): each a rule an object must meet before its code runs here (P8 D10).
enum class PrecompiledRefusal : uint8_t
{
    /// precompile() or loadPrecompiled() on an engine other than the compiled one, or an identity of an
    /// interpreter: no object holds such code.
    NotCompiledEngine,
    /// An object of another format version. verifyObject() and acceptFromTrustedChannel() refuse one first,
    /// so a loaded object never shows it; a reader reporting their refusal in this vocabulary does.
    WrongFormat,
    /// An object another build compiled (cache::BuildIdentity): its code may differ from this build's.
    WrongBuild,
    /// An object compiled for an engine of another identity than the loading engine's.
    IdentityMismatch,
    /// A payload that does not decode (PrecompiledRefused::payload names the defect).
    PayloadMalformed,
    /// Code whose structure fails a check against itself, its module or its target
    /// (object::checkStructure(); PrecompiledRefused::payload names the defect).
    StructureInvalid,
    /// Module bytes whose SHA-256 differs from the hash the payload was compiled from.
    ModuleBytesMismatch,
    /// Module bytes from the caller for an object that carries its own core module.
    UnexpectedModuleBytes,
    /// An identity of another architecture or operating-system ABI than this host's.
    WrongTarget,
    /// An identity whose WebAssembly features the compiled engine does not compile
    /// (compiler::compiledFeatures()).
    UnsupportedFeatures,
    /// An identity whose guard-page layout is no whole number of this host's pages, or is malformed.
    UnalignedGuard,
    /// An identity naming CPU features this CPU lacks (PrecompiledRefused::missing names them).
    MissingCpuFeatures,
    /// Guard-page code for an engine without a fault handler: no fault of it could become its trap.
    FaultHandlerMissing,
    /// A proof of validation (Engine::precompileWithProof()) of another module than the object's, or of an
    /// engine of another identity or other load limits than the loading one's.
    ValidationProofMismatch,
    /// Code compiled for another list of context slot imports than the one asked for.
    ContextSlotsMismatch,
};

/// One row of PrecompiledRefusalTable: a refusal, and how messages name it.
struct PrecompiledRefusalRow
{
    PrecompiledRefusal reason; ///< The refusal, at its enumerator's index.
    std::string_view text;     ///< What a message says of it.
};

/// Every PrecompiledRefusal, in enumerator order.
inline constexpr auto PrecompiledRefusalTable = std::to_array<PrecompiledRefusalRow>({
    { .reason = PrecompiledRefusal::NotCompiledEngine,
      .text = "only the compiled engine has precompiled code" },
    { .reason = PrecompiledRefusal::WrongFormat, .text = "the object is of another format version" },
    { .reason = PrecompiledRefusal::WrongBuild, .text = "another build compiled the object" },
    { .reason = PrecompiledRefusal::IdentityMismatch,
      .text = "the object was compiled for an engine of another identity" },
    { .reason = PrecompiledRefusal::PayloadMalformed, .text = "the object's payload is malformed" },
    { .reason = PrecompiledRefusal::StructureInvalid,
      .text = "the object's code fails its structure checks" },
    { .reason = PrecompiledRefusal::ModuleBytesMismatch,
      .text = "the module bytes are not those the code was compiled from" },
    { .reason = PrecompiledRefusal::UnexpectedModuleBytes,
      .text = "module bytes were given for an object that carries its own" },
    { .reason = PrecompiledRefusal::WrongTarget,
      .text = "the object was compiled for another architecture or operating system" },
    { .reason = PrecompiledRefusal::UnsupportedFeatures,
      .text = "the object names features the compiled engine does not compile" },
    { .reason = PrecompiledRefusal::UnalignedGuard,
      .text = "the object's guard-page layout does not fit this host's pages" },
    { .reason = PrecompiledRefusal::MissingCpuFeatures,
      .text = "the object's code needs CPU features this CPU lacks" },
    { .reason = PrecompiledRefusal::FaultHandlerMissing,
      .text = "guard-page code needs a fault handler the engine lacks" },
    { .reason = PrecompiledRefusal::ValidationProofMismatch,
      .text = "the proof of validation is of another module or engine" },
    { .reason = PrecompiledRefusal::ContextSlotsMismatch,
      .text = "the code was compiled for other context slot imports" },
});

/// The last PrecompiledRefusal enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPrecompiledRefusal = PrecompiledRefusal::ContextSlotsMismatch;

static_assert(
    meta::firstMisplacedRow<LastPrecompiledRefusal>(PrecompiledRefusalTable, &PrecompiledRefusalRow::reason)
        == meta::NoMisplacedRow,
    "PrecompiledRefusalTable must hold one row per PrecompiledRefusal, at the index of its enumerator");

/// The row of @p reason.
/// @param reason A refusal.
/// @return Its PrecompiledRefusalTable row.
[[nodiscard]] constexpr PrecompiledRefusalRow const& precompiledRefusalRow(PrecompiledRefusal reason) noexcept
{
    return PrecompiledRefusalTable[static_cast<std::size_t>(reason)];
}

/// Precompiled code refused: why, and what the refusal names.
struct PrecompiledRefused
{
    PrecompiledRefusal reason = PrecompiledRefusal::NotCompiledEngine; ///< Why.
    /// The payload's defect, for PayloadMalformed and StructureInvalid; none otherwise.
    std::optional<object::PayloadError> payload {};
    /// The CPU features the identity names and this CPU lacks, for MissingCpuFeatures; empty otherwise.
    compiler::machine::CpuFeatures missing {};
    /// Two refusals are equal when every field is.
    bool operator==(PrecompiledRefused const&) const = default;
};

/// A list of context slot imports that does not fit the module it was given with (Engine::load(),
/// Engine::precompileWithProof()): out of order, with a function twice, or naming anything but a function
/// import of its access's type. The caller's mistake, not the module's: a cache that handed out another
/// module's bytes, say.
struct ContextSlotImportsRefused
{
    /// All such refusals are equal.
    bool operator==(ContextSlotImportsRefused const&) const = default;
};

/// Why Engine::load() refused a module: too large to decode, the host out of memory, malformed, invalid,
/// too large to lower or to compile, refused by the compiler, not runnable by the engine on this host, or
/// given with context slot imports that are not its own; and why Engine::precompile() or
/// Engine::loadPrecompiled() refused precompiled code.
using LoadError = std::variant<ModuleTooLarge,
                               HostMemoryExhausted,
                               DecodeError,
                               ValidationError,
                               CompileLimitExceeded,
                               CompileRefused,
                               EngineUnavailable,
                               PrecompiledRefused,
                               ContextSlotImportsRefused>;

/// Whether @p error refuses a module only for an implementation limit rather than for being malformed or
/// invalid, which no limits change. Raising LoadLimits lifts ModuleTooLarge, a decode or validation limit,
/// and a CompileLimitExceeded of CompileLimit::Budget; the other compile limits are the interpreter's own
/// bounds, which no LoadLimits raise (the reference engine loads such a module), and a CompileRefused of a
/// cap is the compiled engine's (EngineConfig::compile raises most). A feature the compiler defers, and an
/// engine unavailable on the host, are no limits.
/// @param error Why the module was refused.
/// @return Whether a ModuleTooLarge or a CompileLimitExceeded, a CompileRefused whose code is an
///         implementation limit (compiler::CompileErrorTable), or a decode or validation error whose row
///         is one (binary::isImplementationLimit(), validate::isImplementationLimit()).
[[nodiscard]] bool isImplementationLimit(LoadError const& error) noexcept;

/// Whether @p error refuses a valid module only because it uses a proposal its engine does not run yet
/// (an engine row's unrunnable proposals): neither malformed nor invalid, and no LoadLimits admit it.
/// @param error Why the module was refused.
/// @return Whether a validation error whose row is unsupported (validate::isUnsupported()).
[[nodiscard]] bool isUnsupported(LoadError const& error) noexcept;

/// The feature an engine must enable to get past @p error, when the module uses one it lacks.
/// @param error Why the module was refused.
/// @return The feature, for a decode or validation error that names the disabled proposal which would
///         decode or admit the module (binary::DecodeError::disabled,
///         validate::ValidationError::disabled); otherwise nothing. Enabling it (closed over its
///         prerequisites) gets the module past that point, where another may be named.
[[nodiscard]] std::optional<Feature> requiredFeature(LoadError const& error) noexcept;

/// Why a module did not load, in words for a person: the kind of refusal, then its detail (the spec's message
/// for a decode or validation error, the compiler's description, the limit and what was asked of it, or why
/// the engine cannot run here).
/// @param error Why the module was refused.
/// @return One line, without a line end: "malformed module: magic header not detected", say.
[[nodiscard]] std::string describe(LoadError const& error);

/// A module an Engine loaded: decoded, validated, described, and lowered for the interpreter or compiled for
/// the compiled one.
///
/// Its imports are only described, never resolved: a module loads whatever it imports, and whether
/// they are satisfied is a question for instantiation. A module is immutable and cheap to copy, every
/// copy sharing one validated module, one set of descriptions and one lowered code, so it may be
/// instantiated by any number of stores, on any thread.
class Module
{
  public:
    /// The passkey of the constructor: only an Engine constructs a Module (and testing::ModuleAccess, which
    /// rewraps one with other code).
    class Key
    {
        Key() = default;
        friend class Engine;
        friend struct testing::ModuleAccess;
    };

    /// Describes a module an engine loaded; reached through Engine::load().
    /// @param key The passkey only an Engine has.
    /// @param validated The module, decoded and validated (checked: not null).
    /// @param engine The identity of the engine that loaded it.
    /// @param code What the engine made of @p validated to run it: the interpreter's lowered module, the
    ///             compiled engine's sealed code; null for the reference engine, which runs the validated
    ///             module itself.
    /// @param contextSlots The context slot imports it was loaded with (contextSlots()).
    Module(Key key,
           std::shared_ptr<validate::ValidatedModule const> validated,
           EngineIdentity const& engine,
           std::shared_ptr<runtime::ModuleCode const> code,
           std::vector<runtime::ContextSlotImport> contextSlots);

    /// A copy, sharing this module's contents.
    ///
    /// There is deliberately no move constructor or move assignment: a moved-from module would hold no
    /// contents, and every member reads them. Moving a module copies it instead, which costs one atomic
    /// increment and leaves the source whole.
    Module(Module const&) = default;

    /// Makes this module a copy of @p other, sharing its contents; moving assigns the same way.
    /// @return This module.
    Module& operator=(Module const&) = default;

    ~Module() = default;

    /// Its imports, in the order of its import section.
    /// @return One description per import, the items of a compact import group each counted alone,
    ///         valid while any copy of this module lives.
    [[nodiscard]] std::span<ImportDescription const> imports() const& noexcept;

    /// Deleted: the descriptions of a temporary module would dangle at the end of the expression.
    [[nodiscard]] std::span<ImportDescription const> imports() const&& = delete;

    /// Its exports, in the order of its export section.
    /// @return One description per export, valid while any copy of this module lives.
    [[nodiscard]] std::span<ExportDescription const> exports() const& noexcept;

    /// Deleted: the descriptions of a temporary module would dangle at the end of the expression.
    [[nodiscard]] std::span<ExportDescription const> exports() const&& = delete;

    /// Its type section, which the concrete type indices of its descriptions index (and a FuncType of
    /// one points into): what reading a description's types across modules needs.
    /// @return The types, in section order, valid while any copy of this module lives.
    [[nodiscard]] std::span<SubType const> types() const& noexcept;

    /// Deleted: the types of a temporary module would dangle at the end of the expression.
    [[nodiscard]] std::span<SubType const> types() const&& = delete;

    /// The recursion groups of its type section, which partition types(): what canonicalizing its types
    /// across modules needs.
    /// @return The groups, in section order, valid while any copy of this module lives.
    [[nodiscard]] std::span<binary::RecursionGroup const> recursionGroups() const& noexcept;

    /// Deleted: the groups of a temporary module would dangle at the end of the expression.
    [[nodiscard]] std::span<binary::RecursionGroup const> recursionGroups() const&& = delete;

    /// The features it was decoded and validated with: those of the engine that loaded it.
    /// @return The feature set.
    [[nodiscard]] FeatureSet features() const noexcept;

    /// The identity of the engine that loaded it, which a store instantiating it must share.
    /// @return The identity, valid while any copy of this module lives.
    [[nodiscard]] EngineIdentity const& engine() const& noexcept;

    /// Deleted: the identity of a temporary module would dangle at the end of the expression.
    [[nodiscard]] EngineIdentity const& engine() const&& = delete;

    /// The function imports it was loaded with as context slot accesses (Engine::load()): what the compiled
    /// engine's code relies on, and any other engine only records.
    /// @return The list, empty for a module loaded alone; valid while any copy of this module lives.
    [[nodiscard]] std::span<runtime::ContextSlotImport const> contextSlots() const& noexcept;

    /// Deleted: the list of a temporary module would dangle at the end of the expression.
    [[nodiscard]] std::span<runtime::ContextSlotImport const> contextSlots() const&& = delete;

    /// What its engine made of it to run it, which every store instantiating it shares: lowered, or
    /// compiled and sealed, once, when it was loaded.
    /// @return The interpreter's lowered module, the compiled engine's execution::CompiledModuleCode; null
    ///         for the reference engine.
    [[nodiscard]] std::shared_ptr<runtime::ModuleCode const> const& code() const noexcept;

    /// Whether the platform enforces the branch-target landing pads of its code (arm64 BTI), as the compiled
    /// engine sealed it: a property of the sealing on this system, which the engine's identity leaves out.
    /// @return The compiled code's state (execution::CompiledModuleCode::branchTargets()); NotRequested for
    ///         the interpreters, whose code carries no pads.
    [[nodiscard]] execution::BranchTargetState branchTargets() const noexcept;

  private:
    friend class Store;
    friend struct ComponentRuntimeAccess;
    friend class debug::CodeMap;
    friend struct testing::ModuleAccess;

    struct Contents;

    /// Describes @p validated's imports and exports.
    /// @param validated The module (checked: not null).
    /// @param engine The identity of the engine that loaded it.
    /// @param code What the engine made of @p validated to run it; null for the reference engine.
    /// @param contextSlots The context slot imports it was loaded with.
    /// @return What every copy of the Module shares.
    [[nodiscard]] static std::shared_ptr<Contents const> describe(
        std::shared_ptr<validate::ValidatedModule const> validated,
        EngineIdentity const& engine,
        std::shared_ptr<runtime::ModuleCode const> code,
        std::vector<runtime::ContextSlotImport> contextSlots);

    /// The validated module it describes, which a Store instantiates and a debugger's CodeMap reads.
    /// @return The validated module, shared with every copy of this one.
    [[nodiscard]] std::shared_ptr<validate::ValidatedModule const> const& validated() const noexcept;

    std::shared_ptr<Contents const> _contents; ///< Shared by every copy; never null, as nothing moves it out.
};

} // namespace isoline::api
