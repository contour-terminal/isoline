// SPDX-License-Identifier: Apache-2.0
//
// isoline_verify_objects <directory>: verifies every `.isoline` file of <directory> under the fixed test key
// (cache::testing::fixedSealingKey()), the key `isoline_spec_runner --write-objects` seals with, and prints
// `verified <count>`. It fails on an object that does not verify, and on a directory with none: the objects
// the spec runner writes are the fuzz corpus's seeds (tests/fuzz), so each must be one the verifier accepts.

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/testing/FixedKey.hpp>

namespace
{

/// The bytes of the file @p path, or none when it cannot be read.
[[nodiscard]] std::vector<std::byte> bytesOf(std::filesystem::path const& path)
{
    auto error = std::error_code {};
    auto const size = std::filesystem::file_size(path, error);
    auto file = std::ifstream { path, std::ios::binary };
    if (error || !file)
        return {};
    auto bytes = std::vector<std::byte>(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        return {};
    return bytes;
}

} // namespace

int main(int argc, char const* argv[])
{
    if (argc != 2)
    {
        std::cerr << "usage: isoline_verify_objects <directory>\n";
        return 2;
    }
    auto const key = isoline::cache::testing::fixedSealingKey();
    auto verified = std::size_t { 0 };
    for (auto const& entry: std::filesystem::directory_iterator { argv[1] })
    {
        if (entry.path().extension() != ".isoline")
            continue;
        auto bytes = bytesOf(entry.path());
        auto const readable = !bytes.empty();
        auto const object =
            isoline::cache::verifyObject(key, std::move(bytes), isoline::cache::ObjectLimits {});
        if (!readable || !object)
        {
            std::cerr << std::format("{}: does not verify\n", entry.path().string());
            return 1;
        }
        ++verified;
    }
    if (verified == 0)
    {
        std::cerr << std::format("{}: holds no object\n", argv[1]);
        return 1;
    }
    std::cout << std::format("verified {}\n", verified);
    return 0;
}
