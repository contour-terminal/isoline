// SPDX-License-Identifier: Apache-2.0
//
// The details of each code's family, as published: detail n is the enumerator listed with it here, and
// the list is every enumerator of the family. An enumerator inserted into a family's C++ enumeration
// renumbers the ones after it, which these lists, checked in by hand, refuse; one appended extends its
// list. Each code has one family at most (ErrorCodeRows), and detail 0 means none.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace api = isoline::api;
namespace binary = isoline::binary;
namespace cache = isoline::cache;
namespace runtime = isoline::runtime;
namespace validate = isoline::validate;

using isoline::c::detail::DetailFamily;
using isoline::c::detail::detailOf;
using isoline::c::detail::ErrorCodeRows;

namespace
{

/// One published detail: its number, and the enumerator it names.
template <typename Enum>
struct Pinned
{
    uint32_t detail = 0;
    Enum value {};
};

/// Checks @p pinned against the family of @p code: every enumerator up to @p last listed once, in order,
/// each the detail it was published as.
template <typename Enum, std::size_t Count>
void checkPinned(isoline_error_code_t code, Enum last, std::array<Pinned<Enum>, Count> const& pinned)
{
    CHECK(Count == static_cast<std::size_t>(last) + 1);
    auto expected = uint32_t { 1 };
    for (auto const& row: pinned)
    {
        INFO("detail " << row.detail);
        CHECK(row.detail == expected++);
        CHECK(detailOf(code, row.value) == row.detail);
    }
}

} // namespace

TEST_CASE("ErrorDetails.DecodeErrorCodeIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_DECODE,
                binary::LastDecodeErrorCode,
                std::to_array<Pinned<binary::DecodeErrorCode>>({
                    { 1, binary::DecodeErrorCode::UnexpectedEnd },
                    { 2, binary::DecodeErrorCode::MagicHeaderNotDetected },
                    { 3, binary::DecodeErrorCode::UnknownBinaryVersion },
                    { 4, binary::DecodeErrorCode::IntegerTooLarge },
                    { 5, binary::DecodeErrorCode::IntegerRepresentationTooLong },
                    { 6, binary::DecodeErrorCode::MalformedSectionId },
                    { 7, binary::DecodeErrorCode::SectionSizeMismatch },
                    { 8, binary::DecodeErrorCode::JunkAfterLastSection },
                    { 9, binary::DecodeErrorCode::MalformedUtf8Encoding },
                    { 10, binary::DecodeErrorCode::TooManyLocals },
                    { 11, binary::DecodeErrorCode::LocalCountOverflow },
                    { 12, binary::DecodeErrorCode::IllegalOpcode },
                    { 13, binary::DecodeErrorCode::MalformedReferenceType },
                    { 14, binary::DecodeErrorCode::MalformedImportKind },
                    { 15, binary::DecodeErrorCode::MalformedMutability },
                    { 16, binary::DecodeErrorCode::IntegerTooLargeForLimits },
                    { 17, binary::DecodeErrorCode::LimitsFlagTooLarge },
                    { 18, binary::DecodeErrorCode::FunctionAndCodeSectionInconsistent },
                    { 19, binary::DecodeErrorCode::DataCountAndDataSectionInconsistent },
                    { 20, binary::DecodeErrorCode::DataCountSectionRequired },
                    { 21, binary::DecodeErrorCode::UnexpectedContentAfterEnd },
                    { 22, binary::DecodeErrorCode::MalformedElementSegmentKind },
                    { 23, binary::DecodeErrorCode::ZeroByteExpected },
                    { 24, binary::DecodeErrorCode::LengthOutOfBounds },
                    { 25, binary::DecodeErrorCode::ImplementationLimitExceeded },
                    { 26, binary::DecodeErrorCode::DuplicateSection },
                    { 27, binary::DecodeErrorCode::SectionOutOfOrder },
                    { 28, binary::DecodeErrorCode::MalformedExportKind },
                    { 29, binary::DecodeErrorCode::MalformedElementKind },
                    { 30, binary::DecodeErrorCode::MalformedDataSegmentKind },
                    { 31, binary::DecodeErrorCode::MalformedFunctionType },
                    { 32, binary::DecodeErrorCode::EndOpcodeExpected },
                    { 33, binary::DecodeErrorCode::MalformedMemopFlags },
                    { 34, binary::DecodeErrorCode::MissingFeaturePrerequisite },
                    { 35, binary::DecodeErrorCode::MalformedLimitsFlags },
                    { 36, binary::DecodeErrorCode::InvalidCustomPageSize },
                    { 37, binary::DecodeErrorCode::MalformedCatchClause },
                    { 38, binary::DecodeErrorCode::NameSubsectionSizeMismatch },
                    { 39, binary::DecodeErrorCode::NameIndexOutOfOrder },
                    { 40, binary::DecodeErrorCode::MalformedCastFlags },
                }));
}

TEST_CASE("ErrorDetails.ValidationErrorCodeIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_VALIDATION,
                validate::LastValidationErrorCode,
                std::to_array<Pinned<validate::ValidationErrorCode>>({
                    { 1, validate::ValidationErrorCode::TypeMismatch },
                    { 2, validate::ValidationErrorCode::UnknownLocal },
                    { 3, validate::ValidationErrorCode::UnknownGlobal },
                    { 4, validate::ValidationErrorCode::UnknownFunction },
                    { 5, validate::ValidationErrorCode::UnknownTable },
                    { 6, validate::ValidationErrorCode::UnknownMemory },
                    { 7, validate::ValidationErrorCode::UnknownType },
                    { 8, validate::ValidationErrorCode::UnknownLabel },
                    { 9, validate::ValidationErrorCode::UnknownElemSegment },
                    { 10, validate::ValidationErrorCode::UnknownDataSegment },
                    { 11, validate::ValidationErrorCode::InvalidResultArity },
                    { 12, validate::ValidationErrorCode::ImmutableGlobal },
                    { 13, validate::ValidationErrorCode::ConstantExpressionRequired },
                    { 14, validate::ValidationErrorCode::DuplicateExportName },
                    { 15, validate::ValidationErrorCode::MultipleMemories },
                    { 16, validate::ValidationErrorCode::MultipleTables },
                    { 17, validate::ValidationErrorCode::AlignmentMustNotBeLarger },
                    { 18, validate::ValidationErrorCode::MemorySizeMustBeAtMost },
                    { 19, validate::ValidationErrorCode::SizeMinimumMustNotBeGreaterThanMaximum },
                    { 20, validate::ValidationErrorCode::StartFunction },
                    { 21, validate::ValidationErrorCode::UndeclaredFunctionReference },
                    { 22, validate::ValidationErrorCode::InvalidLaneIndex },
                    { 23, validate::ValidationErrorCode::UnknownTag },
                    { 24, validate::ValidationErrorCode::OffsetOutOfRange },
                    { 25, validate::ValidationErrorCode::TableSizeMustBeAtMost },
                    { 26, validate::ValidationErrorCode::InvalidCustomPageSize },
                    { 27, validate::ValidationErrorCode::UninitializedLocal },
                    { 28, validate::ValidationErrorCode::NonEmptyTagResultType },
                    { 29, validate::ValidationErrorCode::OperandStackLimitExceeded },
                    { 30, validate::ValidationErrorCode::UnsupportedProposal },
                    { 31, validate::ValidationErrorCode::SharedMemoryMustHaveMaximum },
                    { 32, validate::ValidationErrorCode::AtomicAlignmentMustBeNatural },
                    { 33, validate::ValidationErrorCode::NonFunctionType },
                    { 34, validate::ValidationErrorCode::MultipleSupertypes },
                    { 35, validate::ValidationErrorCode::ForwardSupertype },
                    { 36, validate::ValidationErrorCode::FinalSupertype },
                    { 37, validate::ValidationErrorCode::SubtypeMismatch },
                    { 38, validate::ValidationErrorCode::SubtypeHierarchyTooDeep },
                    { 39, validate::ValidationErrorCode::NonStructType },
                    { 40, validate::ValidationErrorCode::NonArrayType },
                    { 41, validate::ValidationErrorCode::UnknownField },
                    { 42, validate::ValidationErrorCode::PackedField },
                    { 43, validate::ValidationErrorCode::UnpackedField },
                    { 44, validate::ValidationErrorCode::ImmutableField },
                    { 45, validate::ValidationErrorCode::NonDefaultableField },
                    { 46, validate::ValidationErrorCode::PackedArray },
                    { 47, validate::ValidationErrorCode::UnpackedArray },
                    { 48, validate::ValidationErrorCode::ImmutableArray },
                    { 49, validate::ValidationErrorCode::NonDefaultableArray },
                    { 50, validate::ValidationErrorCode::NonNumericArray },
                    { 51, validate::ValidationErrorCode::ArrayTypesDoNotMatch },
                }));
}

TEST_CASE("ErrorDetails.LimitIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_LIMIT_EXCEEDED,
                runtime::LastLimit,
                std::to_array<Pinned<runtime::Limit>>({
                    { 1, runtime::Limit::CallDepth },
                    { 2, runtime::Limit::StackValues },
                    { 3, runtime::Limit::NestedInvocations },
                    { 4, runtime::Limit::MemoryBytes },
                    { 5, runtime::Limit::TableElements },
                    { 6, runtime::Limit::Memories },
                    { 7, runtime::Limit::Tables },
                    { 8, runtime::Limit::Instances },
                    { 9, runtime::Limit::Exceptions },
                    { 10, runtime::Limit::ExceptionValues },
                    { 11, runtime::Limit::Types },
                    { 12, runtime::Limit::Tags },
                    { 13, runtime::Limit::Steps },
                    { 14, runtime::Limit::Functions },
                    { 15, runtime::Limit::GcHeapBytes },
                    { 16, runtime::Limit::HostRoots },
                }));
}

TEST_CASE("ErrorDetails.RefusalIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_GROWTH_REFUSED,
                runtime::LastRefusal,
                std::to_array<Pinned<runtime::Refusal>>({
                    { 1, runtime::Refusal::TypeMaximum },
                    { 2, runtime::Refusal::Limit },
                    { 3, runtime::Refusal::HostMemory },
                    { 4, runtime::Refusal::Guard },
                    { 5, runtime::Refusal::Embedder },
                }));
}

TEST_CASE("ErrorDetails.MismatchKindIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_VALUE_MISMATCH,
                runtime::LastMismatchKind,
                std::to_array<Pinned<runtime::MismatchKind>>({
                    { 1, runtime::MismatchKind::Count },
                    { 2, runtime::MismatchKind::Kind },
                    { 3, runtime::MismatchKind::Heap },
                    { 4, runtime::MismatchKind::NotNullable },
                    { 5, runtime::MismatchKind::ForeignReference },
                }));
}

TEST_CASE("ErrorDetails.InvalidTypeReasonIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_INVALID_ARGUMENT,
                api::LastInvalidTypeReason,
                std::to_array<Pinned<api::InvalidTypeReason>>({
                    { 1, api::InvalidTypeReason::ConcreteTypeIndex },
                    { 2, api::InvalidTypeReason::PageSize },
                    { 3, api::InvalidTypeReason::BottomHeap },
                    { 4, api::InvalidTypeReason::NonReferenceElement },
                    { 5, api::InvalidTypeReason::Shared },
                    { 6, api::InvalidTypeReason::GarbageCollectionHeap },
                    { 7, api::InvalidTypeReason::ObjectsUnrooted },
                }));
    // error.h publishes this family as C constants too.
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::ConcreteTypeIndex)
          == ISOLINE_INVALID_TYPE_CONCRETE_TYPE_INDEX);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::PageSize)
          == ISOLINE_INVALID_TYPE_PAGE_SIZE);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::BottomHeap)
          == ISOLINE_INVALID_TYPE_BOTTOM_HEAP);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::NonReferenceElement)
          == ISOLINE_INVALID_TYPE_NON_REFERENCE_ELEMENT);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::Shared)
          == ISOLINE_INVALID_TYPE_SHARED);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::GarbageCollectionHeap)
          == ISOLINE_INVALID_TYPE_GARBAGE_COLLECTION_HEAP);
    CHECK(detailOf(ISOLINE_ERROR_INVALID_ARGUMENT, api::InvalidTypeReason::ObjectsUnrooted)
          == ISOLINE_INVALID_TYPE_OBJECTS_UNROOTED);
}

TEST_CASE("ErrorDetails.CallFailureIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_CALL,
                api::LastCallFailure,
                std::to_array<Pinned<api::CallFailure>>({
                    { 1, api::CallFailure::Trap },
                    { 2, api::CallFailure::Interrupted },
                    { 3, api::CallFailure::HostFailure },
                    { 4, api::CallFailure::UncaughtException },
                    { 5, api::CallFailure::ArgumentMismatch },
                    { 6, api::CallFailure::ForeignHandle },
                    { 7, api::CallFailure::StoreDeleted },
                }));
}

TEST_CASE("ErrorDetails.PrepareErrorIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_THREAD_PREPARATION_UNAVAILABLE,
                api::LastPrepareError,
                std::to_array<Pinned<api::PrepareError>>({
                    { 1, api::PrepareError::Unavailable },
                    { 2, api::PrepareError::AlternateStackRefused },
                }));
}

TEST_CASE("ErrorDetails.EngineUnavailableReasonIsPinned", "[c-api]")
{
    // Both codes the reasons are reported with number them alike.
    checkPinned(ISOLINE_ERROR_ENGINE_UNAVAILABLE,
                api::LastEngineUnavailableReason,
                std::to_array<Pinned<api::EngineUnavailableReason>>({
                    { 1, api::EngineUnavailableReason::NoBackendForHost },
                    { 2, api::EngineUnavailableReason::CpuFeaturesNotGiven },
                    { 3, api::EngineUnavailableReason::MissingCpuFeatures },
                    { 4, api::EngineUnavailableReason::CodeMemoryRefused },
                    { 5, api::EngineUnavailableReason::TargetRefused },
                    { 6, api::EngineUnavailableReason::ProfilerUnavailable },
                    { 7, api::EngineUnavailableReason::CodeRegistryFull },
                    { 8, api::EngineUnavailableReason::FloatEnvironmentUnpinned },
                    { 9, api::EngineUnavailableReason::GuardPagesWithheld },
                }));
    checkPinned(ISOLINE_ERROR_CPU_FEATURES_MISSING,
                api::LastEngineUnavailableReason,
                std::to_array<Pinned<api::EngineUnavailableReason>>({
                    { 1, api::EngineUnavailableReason::NoBackendForHost },
                    { 2, api::EngineUnavailableReason::CpuFeaturesNotGiven },
                    { 3, api::EngineUnavailableReason::MissingCpuFeatures },
                    { 4, api::EngineUnavailableReason::CodeMemoryRefused },
                    { 5, api::EngineUnavailableReason::TargetRefused },
                    { 6, api::EngineUnavailableReason::ProfilerUnavailable },
                    { 7, api::EngineUnavailableReason::CodeRegistryFull },
                    { 8, api::EngineUnavailableReason::FloatEnvironmentUnpinned },
                    { 9, api::EngineUnavailableReason::GuardPagesWithheld },
                }));
}

TEST_CASE("ErrorDetails.PrecompiledRefusalIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_PRECOMPILED_REFUSED,
                api::LastPrecompiledRefusal,
                std::to_array<Pinned<api::PrecompiledRefusal>>({
                    { 1, api::PrecompiledRefusal::NotCompiledEngine },
                    { 2, api::PrecompiledRefusal::WrongFormat },
                    { 3, api::PrecompiledRefusal::WrongBuild },
                    { 4, api::PrecompiledRefusal::IdentityMismatch },
                    { 5, api::PrecompiledRefusal::PayloadMalformed },
                    { 6, api::PrecompiledRefusal::StructureInvalid },
                    { 7, api::PrecompiledRefusal::ModuleBytesMismatch },
                    { 8, api::PrecompiledRefusal::UnexpectedModuleBytes },
                    { 9, api::PrecompiledRefusal::WrongTarget },
                    { 10, api::PrecompiledRefusal::UnsupportedFeatures },
                    { 11, api::PrecompiledRefusal::UnalignedGuard },
                    { 12, api::PrecompiledRefusal::MissingCpuFeatures },
                    { 13, api::PrecompiledRefusal::FaultHandlerMissing },
                    { 14, api::PrecompiledRefusal::ValidationProofMismatch },
                    { 15, api::PrecompiledRefusal::ContextSlotsMismatch },
                }));
}

TEST_CASE("ErrorDetails.KeyErrorIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_CACHE_KEY,
                cache::LastKeyError,
                std::to_array<Pinned<cache::KeyError>>({
                    { 1, cache::KeyError::WrongSize },
                    { 2, cache::KeyError::NotARegularFile },
                    { 3, cache::KeyError::Exposed },
                    { 4, cache::KeyError::ForeignOwner },
                    { 5, cache::KeyError::AccessUnknown },
                    { 6, cache::KeyError::Unreadable },
                    { 7, cache::KeyError::Unwritable },
                    { 8, cache::KeyError::NotADirectory },
                    { 9, cache::KeyError::NotAName },
                    { 10, cache::KeyError::NotAbsolute },
                }));
}

TEST_CASE("ErrorDetails.StorageErrorCodeIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_CACHE_STORAGE,
                cache::LastStorageErrorCode,
                std::to_array<Pinned<cache::StorageErrorCode>>({
                    { 1, cache::StorageErrorCode::Unavailable },
                    { 2, cache::StorageErrorCode::TooLarge },
                    { 3, cache::StorageErrorCode::Io },
                    { 4, cache::StorageErrorCode::Exposed },
                    { 5, cache::StorageErrorCode::ForeignOwner },
                    { 6, cache::StorageErrorCode::AccessUnknown },
                    { 7, cache::StorageErrorCode::NotADirectory },
                    { 8, cache::StorageErrorCode::Contended },
                }));
}

TEST_CASE("ErrorDetails.ObjectErrorIsPinned", "[c-api]")
{
    checkPinned(ISOLINE_ERROR_OBJECT_REFUSED,
                cache::LastObjectError,
                std::to_array<Pinned<cache::ObjectError>>({
                    { 1, cache::ObjectError::TooLarge },
                    { 2, cache::ObjectError::Truncated },
                    { 3, cache::ObjectError::BadMagic },
                    { 4, cache::ObjectError::UnsupportedFormatVersion },
                    { 5, cache::ObjectError::ForeignKey },
                    { 6, cache::ObjectError::MacMismatch },
                    { 7, cache::ObjectError::NonZeroReserved },
                    { 8, cache::ObjectError::LengthMismatch },
                    { 9, cache::ObjectError::BadSource },
                    { 10, cache::ObjectError::BadIdentity },
                    { 11, cache::ObjectError::ModuleHashMismatch },
                }));
}

TEST_CASE("ErrorDetails.oneFamilyPerCode", "[c-api]")
{
    // A family is the details of the codes that name it, and no code names two: a code's row holds one.
    // The families named are the ones published above, each by the codes listed here.
    auto named = std::set<DetailFamily> {};
    for (auto const& row: ErrorCodeRows)
        if (row.family != DetailFamily::None)
            named.insert(row.family);
    CHECK(named.size() == 13);

    // Outside its family, an enumerator gives detail 0.
    CHECK(detailOf(ISOLINE_ERROR_CALL, runtime::Refusal::Limit) == 0);
    CHECK(detailOf(ISOLINE_ERROR_FOREIGN_STORE, api::CallFailure::ForeignHandle) == 0);
    CHECK(detailOf(ISOLINE_ERROR_OUT_OF_BOUNDS, api::MemoryAccessError::OutOfBounds) == 0);
    CHECK(detailOf(0, binary::DecodeErrorCode::UnexpectedEnd) == 0);
    CHECK(detailOf(ISOLINE_ERROR_DECODE, binary::DecodeErrorCode::UnexpectedEnd) == 1);
}
