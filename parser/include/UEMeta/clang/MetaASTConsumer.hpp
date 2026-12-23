// ReSharper disable CppHidingFunction
#pragma once

#include <string>

#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Sema/SemaConsumer.h>

#include "UEMeta/utility/HeartbeatLogger.hpp"

namespace clang { class Preprocessor; }

namespace UEMeta {
    /**
     * @brief Traverses a translation unit and forwards visited declarations to DeclDb.
     */
    class MetaASTConsumer : public clang::SemaConsumer, public clang::RecursiveASTVisitor<MetaASTConsumer> {
    public:
        MetaASTConsumer(std::string tu_name, clang::Preprocessor& preprocessor);

        [[nodiscard]] bool shouldVisitTemplateInstantiations() const;

        [[nodiscard]] bool shouldVisitImplicitCode() const;

        [[nodiscard]] bool shouldVisitLambdaBody() const;

        bool VisitRecordDecl(clang::RecordDecl* decl);

        bool VisitEnumDecl(clang::EnumDecl* decl);

        bool VisitFunctionDecl(clang::FunctionDecl* decl);

        bool VisitVarDecl(clang::VarDecl* decl);


        void Initialize(clang::ASTContext& context) override;
        void InitializeSema(clang::Sema& analyzer) override;
        void ForgetSema() override;
        void HandleTranslationUnit(clang::ASTContext& context) override;

    private:
        std::string     tu_name;
        HeartbeatLogger parse_logger;
        clang::Preprocessor& preprocessor;
        clang::Sema* sema = nullptr;
    };
} // namespace UEMeta
