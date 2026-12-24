// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/ReentryLane.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidationError.hpp>

/// The names of the lower layers the embedding API is spoken in, re-exported into isoline::api.
///
/// This list *is* the public subset of the feature vocabulary (isoline/Features.hpp), runtime/, binary/,
/// validate/, of compiler/ and execution/ what configures the compiled engine, and of platform/ what guard
/// mode reserves and intercepts faults through: an embedder names these
/// through isoline::api, and api headers spell them unqualified. Every other runtime name is internal,
/// installed but not the embedding API; raw access to a runtime::Store is test-only
/// (api/testing/RuntimeAccess.hpp), because it bypasses every check the api makes.
namespace isoline::api
{

// --- Features ---
using isoline::Feature;
using isoline::FeatureSet;
using isoline::Standard;
using isoline::UnmetPrerequisite;

// --- Values ---
using runtime::F32;
using runtime::F64;
using runtime::I32;
using runtime::I64;
using runtime::Ref;
using runtime::referencesEqual;
using runtime::RefKind;
using runtime::V128;
using runtime::Value;

// --- Addresses ---
using runtime::ExnAddr;
using runtime::FuncAddr;
using runtime::GlobalAddr;
using runtime::MemAddr;
using runtime::TableAddr;
using runtime::TagAddr;

// --- How execution ends abruptly ---
using runtime::Abrupt;
using runtime::HostFailure;
using runtime::HostFailureKind;
using runtime::MismatchKind;
using runtime::specMessage;
using runtime::Thrown;
using runtime::Trap;
using runtime::TrapCode;
using runtime::ValueMismatch;

// --- Host functions ---
using runtime::HostContext;
using runtime::IHostFunction;
using runtime::makeHostFunction;
using runtime::makeTypedHostFunction;
/// What a re-entry callable of makeTypedHostFunction() takes first: typed calls back and its caller's memory.
using execution::ReentryContext;
using runtime::TypedHostKind;

// --- Garbage collection (EngineConfig::collector) ---
using garbagecollection::CollectorKind;
using garbagecollection::CollectorTable;

// --- Interruption and polling ---
using runtime::BulkPollBytes;
using runtime::IInterruptWake;
using runtime::Interrupter;
using runtime::InterruptState;
using runtime::IPollObserver;
using runtime::PollSite;
using runtime::PollSiteTable;
using runtime::StepCharge;
using runtime::stepsCharged;

// --- Memory allocation ---
using runtime::GrowRequest;
using runtime::HeapMemoryAllocator;
using runtime::ILinearMemory;
using runtime::IMemoryAllocator;
using runtime::MemoryRequest;

// --- Shared memories and waiting (the threads proposal) ---
using runtime::DefaultParkSpin;
using runtime::DefaultWaitInterruptSlice;
using runtime::ISharedMemoryAllocator;
using runtime::IWaitEnvironment;
using runtime::ParkSpin;
using runtime::SharedMemoryOptions;
using runtime::SystemWaitEnvironment;
using runtime::WaitPolicy;

// --- Limits and refusals ---
using runtime::AllocationFailure;
using runtime::GrowthRecord;
using runtime::Limit;
using runtime::LimitExceeded;
using runtime::NativeGrantBelowRequired;
using runtime::Refusal;
/// How a refusal and an exceeded limit read (runtime/Limits.hpp): describe(Refusal), describe(LimitExceeded).
using runtime::describe;
using runtime::StoreLimits;

// --- Linking ---
using runtime::LinkError;
using runtime::LinkErrorCode;

// --- Types ---
using binary::AddressType;
using binary::ArrayType;
using binary::CustomSection;
using binary::ExternKind;
using binary::FieldType;
using binary::FuncType;
using binary::GlobalType;
using binary::Limits;
using binary::MemoryType;
using binary::Mutability;
using binary::PackedType;
using binary::SectionAnchor;
using binary::Sharing;
using binary::StorageType;
using binary::StructType;
using binary::SubType;
using binary::TableType;
using binary::ValueKind;
using binary::ValueType;
using runtime::TypeId;

// --- The interpreter's dispatches (EngineConfig::dispatch) ---
using interpreter::availableDispatches;
using interpreter::bestDispatch;
using interpreter::Dispatch;
using interpreter::isAvailable;

// --- Debug code (EngineConfig::debugCode) ---
using runtime::DebugCode;

// --- The compiled engine (EngineConfig::cpuFeatures, ::compile, ::spectre, ::speculationBarrier,
// ::rowContextEntry,
// ::codeMemory,
// ::codeMemoryFactory, ::cpuProbe, ::stackBounds, ::nativeStackBytes) ---
using compiler::compiledFeatures;
/// What an embedder cancels a load with (Engine::load()): cancel() from any thread stops the compile at its
/// next poll, and the load is refused CompileRefused with CompileErrorCode::Cancelled.
using LoadCancellation = compiler::CompileCancellation;
using compiler::CompileError;
using compiler::CompileErrorCode;
using compiler::CompileLimits;
using compiler::RowContextEntry;
using compiler::SpectreGuard;
using compiler::SpeculationBarrier;
using compiler::machine::CpuFeature;
using compiler::machine::CpuFeatures;
using compiler::machine::WideValues;
using execution::BranchTargetEnforcement;
using execution::BranchTargetState;
using execution::CodeMemoryError;
using execution::CodeMemoryFactory;
using execution::HostCpuFeatureProbe;
using execution::hostFrameRule;
using execution::ICodeMemory;
using execution::ICpuFeatureProbe;
using execution::ISealedCode;
using execution::IStackBounds;
using execution::requiredNativeStack;
using execution::SealRequest;
using execution::StackBoundsError;
using execution::ThreadStackBounds;

// --- Guard pages (EngineConfig::guardPages, ::virtualMemory, ::alternateStack): the process's fault handler,
// the layout every memory is reserved with, and the address space and signal stacks it is reserved from ---
using execution::FaultHandler;
using execution::FaultHandlerConfig;
using execution::FaultHandlerError;
using platform::IAlternateStack;
using platform::IFaultInterception;
using platform::IVirtualMemory;
using platform::systemFaultInterception;
using platform::SystemVirtualMemory;
using runtime::layoutOf;
using runtime::LayoutRow;
using runtime::MemoryLayout;
using runtime::MemoryRequirements;

// --- Loading ---
using binary::DecodeError;
using binary::DecodeLimits;
using validate::ValidationError;

} // namespace isoline::api
