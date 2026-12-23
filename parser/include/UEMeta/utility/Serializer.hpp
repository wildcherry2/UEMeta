#pragma once

#include <filesystem>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>

#include "BS_thread_pool.hpp"
#include "UEMeta/clang/DeclUtility.hpp"

namespace UEMeta {
    class Serializer final {
    public:
        static Serializer& getSerializer();

        Serializer(const Serializer&) = delete;
        Serializer(Serializer&&) = delete;
        Serializer& operator=(const Serializer&) = delete;
        Serializer& operator=(Serializer&&) = delete;

        // Waits for queued and running tasks; call from the thread reading the AST.
        // Detached task failures are logged by the tasks themselves.
        void awaitPendingSerializations();

        void saveToString(const google::protobuf::Message* msg, std::string& out) const;

        template <ProtoMessage PT>
            requires (TopLevelProto<PT> || std::same_as<PT, ParserTypes::ForwardDeclarationList> || std::same_as<PT, ParserTypes::LateDeclId> ||
                      std::same_as<PT, ParserTypes::ReflectionCache> || std::same_as<PT, ParserTypes::MangledNames>)
        void saveToFile(const PT* msg, const std::shared_ptr<google::protobuf::Arena>& arena) {
            if (!msg)
                throw std::invalid_argument("Failed to serialize because msg is null!");
            if (!arena)
                throw std::invalid_argument("Failed to serialize because arena is null!");

            const auto&            cfg       = Config::getConfig();
            const std::string_view extension = cfg.getFormat() == Config::SerializationFormat::Json ? ".json" : ".bin";
            const auto&            out_dir   = cfg.getOutputDirectory().getUnderlyingPath();
            std::filesystem::path  filename;
            if constexpr (TopLevelProto<PT>) {
                const ParserTypes::DeclarationMetadata& metadata = msg->metadata();
                if (cfg.prefersFullNameInFileName()) {
                    auto name = std::string_view{metadata.qualified_name()} | std::views::split(std::string_view{"::"}) |
                                std::views::join_with(std::string_view{"."}) | std::ranges::to<std::string>();
                    filename = fmtquill::format("{}-{}.{}", name, metadata.occurrence_index().versions(0).value(), TOP_LEVEL_EXT<PT>);
                }
                else {
                    filename = fmtquill::format("{}-{}.{}", metadata.decl_id().a(), metadata.decl_id().b(), TOP_LEVEL_EXT<PT>);
                }
            }
            else if constexpr (std::same_as<PT, ParserTypes::ForwardDeclarationList>) {
                filename = "fwd";
            }
            else if constexpr (std::same_as<PT, ParserTypes::LateDeclId>) {
                filename = "late_decls";
            }
            else if constexpr (std::same_as<PT, ParserTypes::ReflectionCache>) {
                filename = "reflection";
            }
            else if constexpr (std::same_as<PT, ParserTypes::MangledNames>) {
                filename = "mangled.targets";
            }

            filename += extension;
            saveToFile(msg, arena, out_dir / filename);
        }

    private:
        Serializer() = default;
        ~Serializer() = default;

        void saveToFile(const google::protobuf::Message* msg, const std::shared_ptr<google::protobuf::Arena>& arena,
                        std::filesystem::path out_file_path);

        BS::thread_pool<> serialization_pool;
    };
} // namespace UEMeta
