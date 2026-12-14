#include "UEMeta/clang/MangleDb.hpp"
#include "clang/AST/DeclCXX.h"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/utility/Serializer.hpp"

namespace UEMeta {

    void MangleDb::registerMangledName(const clang::FunctionDecl* const fn, const Hash& decl_id) {
        if (Config::getConfig().getMode() != Config::Mode::Parser_CC // for now
            || fn->isDependentContext()
            || fn->isConsteval()
            || mangled_fns.contains(decl_id)) return;
        return mangleAndRegister(fn, decl_id);
    }
    void MangleDb::registerMangledName(const clang::CXXMethodDecl* const fn, const Hash& decl_id, const bool reflected) {
        if (Config::getConfig().getMode() != Config::Mode::Parser_CC // for now
            || reflected
            || fn->isVirtual()
            || fn->isDeleted()
            || fn->isConsteval()
            || fn->isDependentContext()
            || llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(fn)
            || mangled_fns.contains(decl_id)) return;
        return mangleAndRegister(fn, decl_id);
    }

    void MangleDb::serializeMangledNames() {
        if (const auto& cfg = Config::getConfig(); cfg.getMode() != Config::Mode::Parser_CC) return; // for now
        const auto arena = std::make_shared<google::protobuf::Arena>();
        auto* names = google::protobuf::Arena::Create<ParserTypes::MangledNames>(arena.get());
        for (const auto& [decl_id, mangled_name] : mangled_fns) {
            auto* name = names->add_mangled_names();
            name->set_mangled_name(mangled_name);
            decl_id.putProtoHash(name->mutable_decl_id());
        }

        Serializer::getSerializer().saveToFile(names, arena);
    }
    absl::flat_hash_map<Hash, std::string> MangleDb::mangled_fns{};
    std::optional<clang::ASTNameGenerator> MangleDb::name_generator;

#ifdef UEM_TESTING
    void MangleDb::resetASTContextForTesting(const clang::ASTContext* context) noexcept {
        static const clang::ASTContext* current_context = nullptr;
        if (current_context != context) {
            name_generator.reset();
            current_context = context;
        }
    }
#endif

    void MangleDb::mangleAndRegister(const clang::FunctionDecl* fn, const Hash& decl_id) {
        auto& context = fn->getASTContext();
#ifdef UEM_TESTING
        resetASTContextForTesting(&context);
#endif
        if (!name_generator)
            name_generator.emplace(context);

        std::string mangled = name_generator->getName(fn);
        if (mangled.empty()) throw DeclException(fn, "Failed to mangle function!");
        mangled_fns.emplace(decl_id, std::move(mangled));
    }
}
