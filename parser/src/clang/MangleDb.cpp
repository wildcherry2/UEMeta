#include "UEMeta/clang/MangleDb.hpp"
#include "clang/AST/DeclCXX.h"
#include "clang/Basic/TargetInfo.h"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/utility/Serializer.hpp"
#include "UEMeta/Cli.hpp"

namespace UEMeta {

    void MangleDb::registerMangledName(const clang::FunctionDecl* const fn, const Hash& decl_id) {
        if (Config::getConfig().getMode() != Config::Mode::Parser_CC // for now
            || fn->isDependentContext()
            || fn->isConsteval()
            || llvm::isa<clang::CXXMethodDecl>(fn)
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

    void MangleDb::registerMangledName(const clang::CXXConstructorDecl* fn, const Hash& decl_id) {
        if (Config::getConfig().getMode() != Config::Mode::Parser_CC // for now
            || fn->isDeleted()
            || fn->isDependentContext()
            || fn->isConsteval()
            || mangled_fns.contains(decl_id)) return;

        return mangleAndRegister(fn, decl_id);
    }

    void MangleDb::serializeMangledNames() {
        if (const auto& cfg = Config::getConfig(); cfg.getMode() != Config::Mode::Parser_CC) return; // for now
        const auto arena = std::make_shared<google::protobuf::Arena>();
        auto* names = google::protobuf::Arena::Create<ParserTypes::MangledNames>(arena.get());
        for (const auto& [decl_id, mangled_name] : mangled_fns) {
            ParserTypes::MangledNames_MangledName* name = names->add_mangled_names();
            name->set_mangled_name(mangled_name);
            decl_id.putProtoHash(name->mutable_decl_id());
        }

        for (const auto& [decl_id, mangled_names] : mangled_itanium_ctors) {
            ParserTypes::MangledNames_MangledName* name = names->add_mangled_names();
            name->set_mangled_name(mangled_names.size() > 1 ? mangled_names[1] : std::string(""));
            if (!mangled_names[0].empty()) {
                name->set_mangled_c2(mangled_names[0]);
            }
            decl_id.putProtoHash(name->mutable_decl_id());
        }

        Serializer::getSerializer().saveToFile(names, arena);
    }

    absl::flat_hash_map<Hash, std::string> MangleDb::mangled_fns{};
    absl::flat_hash_map<Hash, std::vector<std::string>> MangleDb::mangled_itanium_ctors{};
    std::optional<clang::ASTNameGenerator> MangleDb::name_generator;

    void MangleDb::ensureNameGeneratorInitialized(const clang::FunctionDecl* fn) {
        auto& context = fn->getASTContext();
#ifdef UEM_TESTING
        resetASTContextForTesting(&context);
#endif
        if (!name_generator)
            name_generator.emplace(context);
    }

#ifdef UEM_TESTING
    void MangleDb::resetASTContextForTesting(const clang::ASTContext* context) noexcept {
        static const clang::ASTContext* current_context = nullptr;
        if (current_context != context) {
            name_generator.reset();
            current_context = context;
        }
    }

#define UEM_STATIC
#else
    #define UEM_STATIC static
#endif

    void MangleDb::mangleAndRegister(const clang::FunctionDecl* fn, const Hash& decl_id) {
        ensureNameGeneratorInitialized(fn);
        std::string mangled = name_generator->getName(fn);
        if (mangled.empty()) throw DeclException(fn, "Failed to mangle function!");
        mangled_fns.emplace(decl_id, std::move(mangled));
    }

    void MangleDb::mangleAndRegister(const clang::CXXConstructorDecl* fn, const Hash& decl_id) {
        ensureNameGeneratorInitialized(fn);
        UEM_STATIC const clang::TargetCXXABI abi = fn->getASTContext().getTargetInfo().getCXXABI();
        if (abi.isMicrosoft()) {
            std::string mangled = name_generator->getName(fn);
            if (mangled.empty()) throw DeclException(fn, "Failed to mangle constructor!");
            mangled_fns.emplace(decl_id, std::move(mangled));
            // don't care about wrapper ctor or whatever
        }
        else if (abi.isItaniumFamily()) {
            // getAllManglings returns [C2, C1] manglings; C1 absent if abstract
            std::vector<std::string> mangled = name_generator->getAllManglings(fn);
            if (mangled.empty()) throw DeclException(fn, "Failed to mangle constructor!");

            // if we only have C2 and it's empty or we have C2 and C1 and they're both empty, warn
            if ((mangled.size() == 1 && mangled[0].empty()) || (mangled.size() > 1 && mangled[1].empty() && mangled[0].empty())) {
                UEM_WARN(DeclException(fn, "Skipping empty manglings for constructor!").what());
                return;
            }

            mangled_itanium_ctors.emplace(decl_id, std::move(mangled));
        }
    }
}

#ifdef UEM_STATIC
#undef UEM_STATIC
#endif
