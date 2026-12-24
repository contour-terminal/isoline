# SPDX-License-Identifier: Apache-2.0
#
# The module model (binary/Module.hpp) with its decoder and encoder, relative to src/isoline/: part of isoline_core,
# or with ISOLINE_BINARY_ONLY the whole library (CMakeLists.txt beside this file).

set(isolineBinarySources
    binary/BranchHints.cpp
    binary/ByteReader.cpp
    binary/Decoder.cpp
    binary/Encoder.cpp
    binary/NameSection.cpp
    binary/Opcode.cpp
    binary/TypeCanon.cpp)
set(isolineBinaryHeaders
    binary/BodyUnits.hpp
    binary/BranchHints.hpp
    binary/ByteReader.hpp
    binary/ByteWriter.hpp
    binary/DecodeError.hpp
    binary/DecodeLimits.hpp
    binary/AtomicAccess.hpp
    binary/MemoryAccess.hpp
    binary/Decoder.hpp
    binary/Encoder.hpp
    binary/Encodings.hpp
    binary/Module.hpp
    binary/NameSection.hpp
    binary/Opcode.hpp
    binary/OpcodeNames.hpp
    binary/Opcodes.def
    binary/TypeCanon.hpp
    binary/Types.hpp)
