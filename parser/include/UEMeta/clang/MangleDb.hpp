#pragma once
#include <optional>
#include <string>
#include "absl/container/flat_hash_map.h"
#include "UEMeta/clang/DeclUtility.hpp"
#include "clang/AST/Mangle.h"

namespace UEMeta {
    /**
     * @brief Stores mangled names of functions that can't be discovered indirectly (via vtable or reflection) or
     * reproduced via codegen (functions in a dependent context). Names that shouldn't be mangled are handled as well.
     * These functions will need AOBs to be found and used directly.
     * @note It's harmless to try to register functions; if they don't meet the preconditions, it returns early.
     */
    class MangleDb final {
    public:

        // todo ctors/dtors, which can have multiple manglings; other funcs can't unless virtual

        /// Register a non-member function
        static void registerMangledName(const clang::FunctionDecl* fn, const Hash& decl_id);
        /// Register a member function
        static void registerMangledName(const clang::CXXMethodDecl* fn, const Hash& decl_id, bool reflected);
        /// Serialize registerd names and their hashes
        static void serializeMangledNames();

#ifdef UEM_TESTING
        /// Release the generator when the test switches or destroys its AST context.
        static void resetASTContextForTesting(const clang::ASTContext* context = nullptr) noexcept;
#endif

    private:
        MangleDb() = default;
        static absl::flat_hash_map<Hash, std::string> mangled_fns;
        static std::optional<clang::ASTNameGenerator> name_generator;

        static void mangleAndRegister(const clang::FunctionDecl* fn, const Hash& decl_id);
    };
}
