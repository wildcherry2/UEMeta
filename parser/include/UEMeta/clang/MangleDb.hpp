#pragma once
#include <string>
#include "absl/container/flat_hash_map.h"
#include "UEMeta/clang/DeclUtility.hpp"

namespace UEMeta {
    class MangleDb final {
    public:
        static void registerMangledName(const clang::FunctionDecl* fn, const Hash& decl_id);
        static void registerMangledName(const clang::CXXMethodDecl* fn, const Hash& decl_id, bool reflected);
        static void serializeMangledNames();
    private:
        MangleDb() = default;
        static absl::flat_hash_map<Hash, std::string> mangled_fns;

        static void mangleAndRegister(const clang::FunctionDecl* fn, const Hash& decl_id);
    };
}