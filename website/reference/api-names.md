# API names

Every name of Isoline's public C++ API, and where the [API reference](https://contour-terminal.github.io/isoline/api/)
documents it. The API is what the `isoline` module exports, from the namespaces `isoline`, `isoline::api`,
`isoline::api::engines` and `isoline::config`. Many of its types are re-exported from the namespaces that implement
them: `isoline::api::HostContext` is `isoline::runtime::HostContext`, for example, and the reference documents it
there. This page does not describe the names; their pages do. It is generated from the module's surface by
`scripts/docs-surface.py`, and the CTest `docs-surface-current` holds it to that.

<!-- api-names:begin -->
| Name | Its page in the reference |
|---|---|
| `isoline::Feature` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::FeatureCount` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::FeatureRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1FeatureRow.html) |
| `isoline::FeatureSet` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1FeatureSet.html) |
| `isoline::FeatureTable` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::HostArchitecture` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::HostFloatEnvironmentPinning` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::HostOperatingSystemAbi` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::LastFeature` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::Standard` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::UnmetPrerequisite` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1UnmetPrerequisite.html) |
| `isoline::Version` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1Version.html) |
| `isoline::api::Abrupt` | [`isoline::runtime::Abrupt`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::AddressType` | [`isoline::binary::AddressType`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::AllocationFailure` | [`isoline::runtime::AllocationFailure`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1AllocationFailure.html) |
| `isoline::api::ArrayType` | [`isoline::binary::ArrayType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1ArrayType.html) |
| `isoline::api::ArrayTypeHandle` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1ArrayTypeHandle.html) |
| `isoline::api::BoundInvocationKey` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1BoundInvocationKey.html) |
| `isoline::api::BoundInvocationScope` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1BoundInvocationScope.html) |
| `isoline::api::BoundsChoice` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::BranchTargetEnforcement` | [`isoline::compiler::BranchTargetEnforcement`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::BranchTargetState` | [`isoline::execution::BranchTargetState`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::BulkGranule` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1BulkGranule.html) |
| `isoline::api::BulkPollBytes` | [`isoline::runtime::BulkPollBytes`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::CallError` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1CallError.html) |
| `isoline::api::CallFailure` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::CallerModuleBytes` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1CallerModuleBytes.html) |
| `isoline::api::CodeMemoryError` | [`isoline::execution::CodeMemoryError`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::CodeMemoryFactory` | [`isoline::execution::CodeMemoryFactory`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::CollectorKey` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1CollectorKey.html) |
| `isoline::api::CollectorKind` | [`isoline::garbagecollection::CollectorKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1garbagecollection.html) |
| `isoline::api::CollectorTable` | [`isoline::garbagecollection::CollectorTable`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1garbagecollection.html) |
| `isoline::api::CompileError` | [`isoline::compiler::CompileError`](https://contour-terminal.github.io/isoline/api/structisoline_1_1compiler_1_1CompileError.html) |
| `isoline::api::CompileErrorCode` | [`isoline::compiler::CompileErrorCode`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::CompileLimit` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::CompileLimitExceeded` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1CompileLimitExceeded.html) |
| `isoline::api::CompileLimitRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1CompileLimitRow.html) |
| `isoline::api::CompileLimitTable` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::CompileLimits` | [`isoline::compiler::CompileLimits`](https://contour-terminal.github.io/isoline/api/structisoline_1_1compiler_1_1CompileLimits.html) |
| `isoline::api::CompileRefused` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1CompileRefused.html) |
| `isoline::api::ComponentRuntimeAccess` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ContextSlotImportsRefused` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ContextSlotImportsRefused.html) |
| `isoline::api::CpuFeature` | [`isoline::compiler::machine::CpuFeature`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler_1_1machine.html) |
| `isoline::api::CpuFeatureChoice` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::CpuFeatures` | [`isoline::compiler::machine::CpuFeatures`](https://contour-terminal.github.io/isoline/api/classisoline_1_1compiler_1_1machine_1_1CpuFeatures.html) |
| `isoline::api::CustomSection` | [`isoline::binary::CustomSection`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1CustomSection.html) |
| `isoline::api::DebugCode` | [`isoline::runtime::DebugCode`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::DebuggerCallEnd` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::DebuggerCallOutcome` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::DebuggerKey` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1DebuggerKey.html) |
| `isoline::api::DecodeError` | [`isoline::binary::DecodeError`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1DecodeError.html) |
| `isoline::api::DecodeLimits` | [`isoline::binary::DecodeLimits`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1DecodeLimits.html) |
| `isoline::api::DefaultParkSpin` | [`isoline::runtime::DefaultParkSpin`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::DefaultReservedStackBytes` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::DefaultWaitInterruptSlice` | [`isoline::runtime::DefaultWaitInterruptSlice`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::DefineError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::Dispatch` | [`isoline::interpreter::Dispatch`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1interpreter.html) |
| `isoline::api::Engine` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Engine.html) |
| `isoline::api::EngineChoice` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineChoice.html) |
| `isoline::api::EngineChoiceEnvironment` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineChoiceEnvironment.html) |
| `isoline::api::EngineChoiceError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::EngineChoiceFailure` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineChoiceFailure.html) |
| `isoline::api::EngineChoiceRequest` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineChoiceRequest.html) |
| `isoline::api::EngineConfig` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineConfig.html) |
| `isoline::api::EngineIdentity` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineIdentity.html) |
| `isoline::api::EngineMismatch` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineMismatch.html) |
| `isoline::api::EngineNameError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::EngineUnavailable` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineUnavailable.html) |
| `isoline::api::EngineUnavailableReason` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::EngineUnavailableRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1EngineUnavailableRow.html) |
| `isoline::api::EngineUnavailableTable` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ExecutionContextKey` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1ExecutionContextKey.html) |
| `isoline::api::ExecutionEngine` | [`isoline::runtime::ExecutionEngine`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::ExecutionEngineChoice` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ExecutionEngineChoice.html) |
| `isoline::api::ExecutionMode` | [`isoline::runtime::ExecutionMode`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::ExnAddr` | [`isoline::runtime::ExnAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::ExportAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ExportDescription` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ExportDescription.html) |
| `isoline::api::Extern` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ExternAlternative` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ExternKind` | [`isoline::binary::ExternKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::ExternType` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::F32` | [`isoline::runtime::F32`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1F32.html) |
| `isoline::api::F64` | [`isoline::runtime::F64`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1F64.html) |
| `isoline::api::FaultHandler` | [`isoline::execution::FaultHandler`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1FaultHandler.html) |
| `isoline::api::FaultHandlerConfig` | [`isoline::execution::FaultHandlerConfig`](https://contour-terminal.github.io/isoline/api/structisoline_1_1execution_1_1FaultHandlerConfig.html) |
| `isoline::api::FaultHandlerError` | [`isoline::execution::FaultHandlerError`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::FaultHandlerResult` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::Feature` | [`isoline::Feature`](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::api::FeatureSet` | [`isoline::FeatureSet`](https://contour-terminal.github.io/isoline/api/classisoline_1_1FeatureSet.html) |
| `isoline::api::FieldType` | [`isoline::binary::FieldType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1FieldType.html) |
| `isoline::api::ForeignHandle` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ForeignHandle.html) |
| `isoline::api::ForeignImport` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ForeignImport.html) |
| `isoline::api::ForwarderKey` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1ForwarderKey.html) |
| `isoline::api::FuncAddr` | [`isoline::runtime::FuncAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::FuncType` | [`isoline::binary::FuncType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1FuncType.html) |
| `isoline::api::Function` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Function.html) |
| `isoline::api::FunctionRefError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::Global` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Global.html) |
| `isoline::api::GlobalAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::GlobalAddr` | [`isoline::runtime::GlobalAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::GlobalType` | [`isoline::binary::GlobalType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1GlobalType.html) |
| `isoline::api::GrowRequest` | [`isoline::runtime::GrowRequest`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1GrowRequest.html) |
| `isoline::api::GrowthRecord` | [`isoline::runtime::GrowthRecord`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1GrowthRecord.html) |
| `isoline::api::GuardPageMode` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1GuardPageMode.html) |
| `isoline::api::HeapMemoryAllocator` | [`isoline::runtime::HeapMemoryAllocator`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1HeapMemoryAllocator.html) |
| `isoline::api::HostContext` | [`isoline::runtime::HostContext`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1HostContext.html) |
| `isoline::api::HostCpuFeatureProbe` | [`isoline::execution::HostCpuFeatureProbe`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1HostCpuFeatureProbe.html) |
| `isoline::api::HostFacts` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1HostFacts.html) |
| `isoline::api::HostFailure` | [`isoline::runtime::HostFailure`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1HostFailure.html) |
| `isoline::api::HostFailureKind` | [`isoline::runtime::HostFailureKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::HostMemoryExhausted` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1HostMemoryExhausted.html) |
| `isoline::api::I32` | [`isoline::runtime::I32`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1I32.html) |
| `isoline::api::I64` | [`isoline::runtime::I64`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1I64.html) |
| `isoline::api::IAlternateStack` | [`isoline::platform::IAlternateStack`](https://contour-terminal.github.io/isoline/api/classisoline_1_1platform_1_1IAlternateStack.html) |
| `isoline::api::ICodeMemory` | [`isoline::execution::ICodeMemory`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1ICodeMemory.html) |
| `isoline::api::ICpuFeatureProbe` | [`isoline::execution::ICpuFeatureProbe`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1ICpuFeatureProbe.html) |
| `isoline::api::IDebuggerStops` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1IDebuggerStops.html) |
| `isoline::api::IFaultHandlerProvider` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1IFaultHandlerProvider.html) |
| `isoline::api::IFaultInterception` | [`isoline::platform::IFaultInterception`](https://contour-terminal.github.io/isoline/api/classisoline_1_1platform_1_1IFaultInterception.html) |
| `isoline::api::IHostFunction` | [`isoline::runtime::IHostFunction`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1IHostFunction.html) |
| `isoline::api::IInterruptWake` | [`isoline::runtime::IInterruptWake`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1IInterruptWake.html) |
| `isoline::api::ILinearMemory` | [`isoline::runtime::ILinearMemory`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1ILinearMemory.html) |
| `isoline::api::IMemoryAllocator` | [`isoline::runtime::IMemoryAllocator`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1IMemoryAllocator.html) |
| `isoline::api::IPollObserver` | [`isoline::runtime::IPollObserver`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1IPollObserver.html) |
| `isoline::api::ISealedCode` | [`isoline::execution::ISealedCode`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1ISealedCode.html) |
| `isoline::api::ISharedMemoryAllocator` | [`isoline::runtime::ISharedMemoryAllocator`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1ISharedMemoryAllocator.html) |
| `isoline::api::IStackBounds` | [`isoline::execution::IStackBounds`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1IStackBounds.html) |
| `isoline::api::IThreadResource` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1IThreadResource.html) |
| `isoline::api::IVirtualMemory` | [`isoline::platform::IVirtualMemory`](https://contour-terminal.github.io/isoline/api/classisoline_1_1platform_1_1IVirtualMemory.html) |
| `isoline::api::IWaitEnvironment` | [`isoline::runtime::IWaitEnvironment`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1IWaitEnvironment.html) |
| `isoline::api::IdentityInputs` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1IdentityInputs.html) |
| `isoline::api::ImportCountMismatch` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ImportCountMismatch.html) |
| `isoline::api::ImportDescription` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ImportDescription.html) |
| `isoline::api::Imports` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Imports.html) |
| `isoline::api::InitValueMismatch` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1InitValueMismatch.html) |
| `isoline::api::Instance` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Instance.html) |
| `isoline::api::InstantiateError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::InterpretedTarget` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::InterruptState` | [`isoline::runtime::InterruptState`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Interrupter` | [`isoline::runtime::Interrupter`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1Interrupter.html) |
| `isoline::api::InvalidSharedMemory` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::InvalidType` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1InvalidType.html) |
| `isoline::api::InvalidTypeReason` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::InvocationScope` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1InvocationScope.html) |
| `isoline::api::LastCallFailure` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastCompileLimit` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastEngineChoiceError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastEngineUnavailableReason` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastExportAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastFunctionRefError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastGlobalAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastInvalidSharedMemory` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastInvalidTypeReason` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastMemoryAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastPrecompiledRefusal` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastPrepareError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastStoreError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LastTableAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LayoutRow` | [`isoline::runtime::LayoutRow`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Limit` | [`isoline::runtime::Limit`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::LimitExceeded` | [`isoline::runtime::LimitExceeded`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1LimitExceeded.html) |
| `isoline::api::Limits` | [`isoline::binary::Limits`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1Limits.html) |
| `isoline::api::LinkError` | [`isoline::runtime::LinkError`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1LinkError.html) |
| `isoline::api::LinkErrorCode` | [`isoline::runtime::LinkErrorCode`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Linkage` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LoadCancellation` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LoadError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::LoadLimits` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1LoadLimits.html) |
| `isoline::api::MemAddr` | [`isoline::runtime::MemAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Memory` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Memory.html) |
| `isoline::api::MemoryAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::MemoryBytes` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1MemoryBytes.html) |
| `isoline::api::MemoryGrowthError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::MemoryLayout` | [`isoline::runtime::MemoryLayout`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1MemoryLayout.html) |
| `isoline::api::MemoryRequest` | [`isoline::runtime::MemoryRequest`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1MemoryRequest.html) |
| `isoline::api::MemoryRequirements` | [`isoline::runtime::MemoryRequirements`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1MemoryRequirements.html) |
| `isoline::api::MemorySize` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1MemorySize.html) |
| `isoline::api::MemoryType` | [`isoline::binary::MemoryType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1MemoryType.html) |
| `isoline::api::MismatchKind` | [`isoline::runtime::MismatchKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Module` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Module.html) |
| `isoline::api::ModuleLevel` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ModuleTooLarge` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ModuleTooLarge.html) |
| `isoline::api::Mutability` | [`isoline::binary::Mutability`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::NativeGrantBelowRequired` | [`isoline::runtime::NativeGrantBelowRequired`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1NativeGrantBelowRequired.html) |
| `isoline::api::ObserverPollsMissing` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1ObserverPollsMissing.html) |
| `isoline::api::OwnedRoot` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1OwnedRoot.html) |
| `isoline::api::PackedType` | [`isoline::binary::PackedType`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::ParkSpin` | [`isoline::runtime::ParkSpin`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1ParkSpin.html) |
| `isoline::api::PollSite` | [`isoline::runtime::PollSite`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::PollSiteTable` | [`isoline::runtime::PollSiteTable`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::PrecompiledModule` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1PrecompiledModule.html) |
| `isoline::api::PrecompiledRefusal` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::PrecompiledRefusalRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1PrecompiledRefusalRow.html) |
| `isoline::api::PrecompiledRefusalTable` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::PrecompiledRefused` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1PrecompiledRefused.html) |
| `isoline::api::PrepareError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::ReentryContext` | [`isoline::execution::ReentryContext`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1ReentryContext.html) |
| `isoline::api::Ref` | [`isoline::runtime::Ref`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1Ref.html) |
| `isoline::api::RefError` | [`isoline::runtime::RefError`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::RefKind` | [`isoline::runtime::RefKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::Refusal` | [`isoline::runtime::Refusal`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::RootScope` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1RootScope.html) |
| `isoline::api::RowContextEntry` | [`isoline::compiler::RowContextEntry`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::SealRequest` | [`isoline::execution::SealRequest`](https://contour-terminal.github.io/isoline/api/structisoline_1_1execution_1_1SealRequest.html) |
| `isoline::api::SectionAnchor` | [`isoline::binary::SectionAnchor`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::SharedAtomicValue` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::SharedMemory` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1SharedMemory.html) |
| `isoline::api::SharedMemoryError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::SharedMemoryOptions` | [`isoline::runtime::SharedMemoryOptions`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1SharedMemoryOptions.html) |
| `isoline::api::Sharing` | [`isoline::binary::Sharing`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::SpectreGuard` | [`isoline::compiler::SpectreGuard`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::SpeculationBarrier` | [`isoline::compiler::SpeculationBarrier`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::StackBoundsError` | [`isoline::execution::StackBoundsError`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::StackFit` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::StackId` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1StackId.html) |
| `isoline::api::Standard` | [`isoline::Standard`](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::api::StepCharge` | [`isoline::runtime::StepCharge`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::StorageType` | [`isoline::binary::StorageType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1StorageType.html) |
| `isoline::api::Store` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Store.html) |
| `isoline::api::StoreDeleted` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1StoreDeleted.html) |
| `isoline::api::StoreError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::StoreId` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1StoreId.html) |
| `isoline::api::StoreLimits` | [`isoline::runtime::StoreLimits`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1StoreLimits.html) |
| `isoline::api::StoreOptions` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1StoreOptions.html) |
| `isoline::api::StructType` | [`isoline::binary::StructType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1StructType.html) |
| `isoline::api::StructTypeHandle` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1StructTypeHandle.html) |
| `isoline::api::SubType` | [`isoline::binary::SubType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1SubType.html) |
| `isoline::api::SystemVirtualMemory` | [`isoline::platform::SystemVirtualMemory`](https://contour-terminal.github.io/isoline/api/classisoline_1_1platform_1_1SystemVirtualMemory.html) |
| `isoline::api::SystemWaitEnvironment` | [`isoline::runtime::SystemWaitEnvironment`](https://contour-terminal.github.io/isoline/api/classisoline_1_1runtime_1_1SystemWaitEnvironment.html) |
| `isoline::api::Table` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Table.html) |
| `isoline::api::TableAccessError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::TableAddr` | [`isoline::runtime::TableAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::TableGrowthError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::TableType` | [`isoline::binary::TableType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1TableType.html) |
| `isoline::api::Tag` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1Tag.html) |
| `isoline::api::TagAddr` | [`isoline::runtime::TagAddr`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::TagType` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1TagType.html) |
| `isoline::api::ThreadPreparation` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1ThreadPreparation.html) |
| `isoline::api::ThreadStackBounds` | [`isoline::execution::ThreadStackBounds`](https://contour-terminal.github.io/isoline/api/classisoline_1_1execution_1_1ThreadStackBounds.html) |
| `isoline::api::Thrown` | [`isoline::runtime::Thrown`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1Thrown.html) |
| `isoline::api::Trap` | [`isoline::runtime::Trap`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1Trap.html) |
| `isoline::api::TrapCode` | [`isoline::runtime::TrapCode`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::TypeId` | [`isoline::runtime::TypeId`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::TypedCall` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::TypedCallError` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1TypedCallError.html) |
| `isoline::api::TypedCallFailure` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::TypedHostKind` | [`isoline::runtime::TypedHostKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::UncaughtException` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1UncaughtException.html) |
| `isoline::api::UnmetPrerequisite` | [`isoline::UnmetPrerequisite`](https://contour-terminal.github.io/isoline/api/structisoline_1_1UnmetPrerequisite.html) |
| `isoline::api::V128` | [`isoline::runtime::V128`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1V128.html) |
| `isoline::api::ValidationError` | [`isoline::validate::ValidationError`](https://contour-terminal.github.io/isoline/api/structisoline_1_1validate_1_1ValidationError.html) |
| `isoline::api::ValidationProof` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1api_1_1ValidationProof.html) |
| `isoline::api::Value` | [`isoline::runtime::Value`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::ValueKind` | [`isoline::binary::ValueKind`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1binary.html) |
| `isoline::api::ValueMismatch` | [`isoline::runtime::ValueMismatch`](https://contour-terminal.github.io/isoline/api/structisoline_1_1runtime_1_1ValueMismatch.html) |
| `isoline::api::ValueType` | [`isoline::binary::ValueType`](https://contour-terminal.github.io/isoline/api/structisoline_1_1binary_1_1ValueType.html) |
| `isoline::api::WaitPolicy` | [`isoline::runtime::WaitPolicy`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::WideValues` | [`isoline::compiler::machine::WideValues`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler_1_1machine.html) |
| `isoline::api::availableDispatches` | [`isoline::interpreter::availableDispatches`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1interpreter.html) |
| `isoline::api::bestDispatch` | [`isoline::interpreter::bestDispatch`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1interpreter.html) |
| `isoline::api::bestExecutionEngine` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::callerSharedMemory` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::checkCompiledHere` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::checkIdentityRunnableHere` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::chooseEngine` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::compileConfigOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::compileLimitRow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::compiledFeatures` | [`isoline::compiler::compiledFeatures`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1compiler.html) |
| `isoline::api::compiledPart` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::describe` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::describe` | [`isoline::runtime::describe`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::engineUnavailableRow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::engines::CodeOutcome` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::CompileUse` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::DebugCodeUse` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::DispatchUse` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::EngineRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1engines_1_1EngineRow.html) |
| `isoline::api::engines::EngineUseRow` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1engines_1_1EngineUseRow.html) |
| `isoline::api::engines::EngineUseTable` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::ExecutorOutcome` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::ExecutorRequest` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1api_1_1engines_1_1ExecutorRequest.html) |
| `isoline::api::engines::admitsDebugCode` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::bestExecutionEngineFor` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::checkCompiledHere` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::checkCompiledHost` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::engineUseOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::guardPageLayoutOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::lacksObserverPolls` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::loadErrorOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::profilerSinkOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::rowNamed` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::rowOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::runsObjects` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::engines::targetRefusalOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api_1_1engines.html) |
| `isoline::api::executionEngineName` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::hostFrameRule` | [`isoline::execution::hostFrameRule`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::hostLayoutRow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::hostTarget` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::identityOf` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::isAvailable` | [`isoline::interpreter::isAvailable`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1interpreter.html) |
| `isoline::api::isImplementationLimit` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::isUnsupported` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::layoutFitsPages` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::layoutOf` | [`isoline::runtime::layoutOf`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::makeHostFunction` | [`isoline::runtime::makeHostFunction`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::makeTypedHostFunction` | [`isoline::runtime::makeTypedHostFunction`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::parseExecutionEngine` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::precompiledRefusalRow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::referencesEqual` | [`isoline::runtime::referencesEqual`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::requiredFeature` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1api.html) |
| `isoline::api::requiredNativeStack` | [`isoline::execution::requiredNativeStack`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1execution.html) |
| `isoline::api::specMessage` | [`isoline::runtime::specMessage`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::stepsCharged` | [`isoline::runtime::stepsCharged`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1runtime.html) |
| `isoline::api::systemFaultInterception` | [`isoline::platform::systemFaultInterception`](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1platform.html) |
| `isoline::config::versionMajor` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1config.html) |
| `isoline::config::versionMinor` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1config.html) |
| `isoline::config::versionPatch` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1config.html) |
| `isoline::config::versionPrerelease` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1config.html) |
| `isoline::config::versionString` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1config.html) |
| `isoline::debug::BorrowedException` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1BorrowedException.html) |
| `isoline::debug::BreakpointError` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1BreakpointError.html) |
| `isoline::debug::BreakpointErrorCode` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::BreakpointId` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1BreakpointId.html) |
| `isoline::debug::CallRefusal` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::CodeLocation` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1CodeLocation.html) |
| `isoline::debug::CodeMap` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1CodeMap.html) |
| `isoline::debug::DebugError` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::DebugValue` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::Debugger` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1Debugger.html) |
| `isoline::debug::DebuggerOptions` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1DebuggerOptions.html) |
| `isoline::debug::ExceptionInfo` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1ExceptionInfo.html) |
| `isoline::debug::FrameInfo` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1FrameInfo.html) |
| `isoline::debug::FrameKind` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::FunctionDefinition` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1FunctionDefinition.html) |
| `isoline::debug::GuestCallError` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1GuestCallError.html) |
| `isoline::debug::IDebugHandler` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1IDebugHandler.html) |
| `isoline::debug::OffsetRange` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1OffsetRange.html) |
| `isoline::debug::PausedGuest` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1PausedGuest.html) |
| `isoline::debug::Resume` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1Resume.html) |
| `isoline::debug::ResumeKind` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::StepBudget` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1StepBudget.html) |
| `isoline::debug::StopAtEntry` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::StopOnThrow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::StopOnTrap` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::StopReason` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::SuspendedStack` | [its own](https://contour-terminal.github.io/isoline/api/classisoline_1_1debug_1_1SuspendedStack.html) |
| `isoline::debug::ThrowInstruction` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline_1_1debug.html) |
| `isoline::debug::ThrownException` | [its own](https://contour-terminal.github.io/isoline/api/structisoline_1_1debug_1_1ThrownException.html) |
| `isoline::featureRow` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
| `isoline::version` | [its own](https://contour-terminal.github.io/isoline/api/namespaceisoline.html) |
<!-- api-names:end -->
