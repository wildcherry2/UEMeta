#pragma once
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "TopLevel.pb.h"
#include "UEMeta/Cli.hpp"
#include "boost/hash2/xxh3.hpp"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/Basic/Specifiers.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

namespace clang {
    class ConceptReference;
    class RequiresExpr;
    class TemplateArgument;
    class TemplateParameterList;
}

namespace UEMeta {
    template <typename T>
    concept WrapableDecl = std::same_as<clang::VarDecl, T> || std::same_as<clang::FieldDecl, T> || std::same_as<clang::FunctionDecl, T> ||
                           std::same_as<clang::EnumDecl, T> || std::same_as<clang::RecordDecl, T> || std::same_as<clang::CXXMethodDecl, T>;

    template <typename T>
    concept TopLevelProto = std::same_as<ParserTypes::TLEnumDeclaration, T> || std::same_as<ParserTypes::TLRecordDeclaration, T> ||
                           std::same_as<ParserTypes::TLGlobalVariableDeclaration, T> || std::same_as<ParserTypes::TLFreeFunctionDeclaration, T>;

    template <TopLevelProto T>
    inline constexpr std::string_view TOP_LEVEL_EXT;

    template <>
    inline constexpr std::string_view TOP_LEVEL_EXT<ParserTypes::TLEnumDeclaration> = "enum";
    template <>
    inline constexpr std::string_view TOP_LEVEL_EXT<ParserTypes::TLRecordDeclaration> = "record";
    template <>
    inline constexpr std::string_view TOP_LEVEL_EXT<ParserTypes::TLGlobalVariableDeclaration> = "var";
    template <>
    inline constexpr std::string_view TOP_LEVEL_EXT<ParserTypes::TLFreeFunctionDeclaration> = "function";

    template <typename T>
    concept TagDeclDerived = std::derived_from<T, clang::TagDecl>;

    template <typename T>
    concept TemplateSpecializableDeclType = (WrapableDecl<T> || std::same_as<clang::CXXRecordDecl, T>) && requires(const T* a) {
        { a->getTemplateSpecializationKind() } -> std::same_as<clang::TemplateSpecializationKind>;
    };

    template <typename T>
    concept ProtoMessage = std::derived_from<T, google::protobuf::Message>;

    uint64_t allocateDeclOccurrence();
    void     resetDeclOccurrences();

    void putContextFQN(llvm::raw_string_ostream& out_stream, const clang::Decl* for_decl,
                       bool flatten_anonymous_namespace = false);
    [[nodiscard]] clang::PrintingPolicy getPrintingPolicyForDependence(const clang::ASTContext& context, bool is_dependent);

    /// Share parameter spellings while carrying the active scope's numbering into a nested wrapper.
    class TemplateContext {
    public:
        using Spellings = std::unordered_map<const clang::Decl*, std::string>;
        [[nodiscard]] const Spellings& getSpellings() const { return *spellings; }

    private:
        friend class TemplateHashPrinter;
        std::shared_ptr<Spellings> spellings = std::make_shared<Spellings>();
        //   template<class T> struct Box {};
        //   template<class T> struct Box<T*> {};
        // The stored T* argument has a canonical pointee with getDecl() == nullptr,
        // depth 0, and index 0. The list at depth 0 supplies T's Decl* via getParam(0).
        // Looking up that pointer in spellings gives @0, so the hash fragment is @0 *.
        llvm::SmallDenseMap<unsigned, const clang::TemplateParameterList*, 4> parameter_lists;
        std::size_t next_ordinal = 0;
    };

    /// Render declaration hash fragments from Clang AST nodes using shared template parameter ordinals.
    class TemplateHashPrinter {
    public:
        /// Register this declaration's parameters on entry, continuing the supplied context's numbering.
        explicit TemplateHashPrinter(const clang::Decl* decl, TemplateContext enclosing = {});

        [[nodiscard]] const TemplateContext& getTemplateContext() const { return template_context; }
        [[nodiscard]] bool hasTemplateParameters() const { return template_context.next_ordinal != 0; }
        [[nodiscard]] std::string getTypeHash(clang::QualType type) const;

        /// Render the enclosing scope, including template arguments in dependent owner types.
        void printContext(llvm::raw_ostream& os, const clang::Decl* named_decl) const;
        void printArgument(llvm::raw_ostream& os, const clang::TemplateArgument& argument) const;
        void printConcept(llvm::raw_ostream& os, const clang::ConceptReference& concept_ref) const;
        void printExpression(llvm::raw_ostream& os, const clang::Expr* expression) const;

        /// Make a template template parameter's own parameters visible while visiting its parameter list.
        /// \code{.cpp}
        /// template<template<class U, U N> class C>
        /// using Example = C<int, 0>;
        /// \endcode
        /// U is visible in U N and its scope ends with C's inner template head.
        /// C belongs to the enclosing parameter list and is visible in the alias.
        void withParameterScope(const clang::TemplateParameterList* params, llvm::function_ref<void()> visit) const;

    private:
        [[nodiscard]] clang::ASTContext& getASTContext() const { return decl->getASTContext(); }
        void registerTemplateParameters(const clang::TemplateParameterList* params) const;
        [[nodiscard]] std::string_view templateSpelling(const clang::Decl* param) const;
        bool printTemplateParameter(llvm::raw_ostream& os, const clang::Decl* param, unsigned depth, unsigned index) const;
        void printQualifier(llvm::raw_ostream& os, clang::NestedNameSpecifier qualifier) const;
        void printTemplateName(llvm::raw_ostream& os, clang::TemplateName name) const;
        void printArguments(llvm::raw_ostream& os, llvm::ArrayRef<clang::TemplateArgument> args,
                            const clang::TemplateParameterList* params = nullptr) const;
        void printExpression(llvm::raw_ostream& os, const clang::Expr* expression, bool canonical_decltype) const;
        void printRequiresExpression(llvm::raw_ostream& os, const clang::RequiresExpr& expression) const;
        void printType(llvm::raw_ostream& os, clang::QualType type) const;

        const clang::Decl* decl;
        mutable TemplateContext template_context;
        mutable llvm::SmallVector<const clang::ParmVarDecl*, 4> requires_parameters;
    };

    struct Hash {
        uint64_t a;
        uint64_t b;

        explicit Hash(boost::hash2::xxh3_128& hasher);
        explicit Hash(const ParserTypes::Hash& hash);
        Hash() = default;

        void putProtoHash(ParserTypes::Hash* hash) const;

        friend bool operator==(const Hash& lhs, const Hash& rhs) { return lhs.a == rhs.a && lhs.b == rhs.b; }

        friend bool operator!=(const Hash& lhs, const Hash& rhs) { return !(lhs == rhs); }

        template <typename H>
        friend H AbslHashValue(H state, const Hash& h) {
            return H::combine(std::move(state), h.a, h.b);
        }

        explicit operator bool() const { return a || b; }
    };

    template <typename T>
    concept Stringish = std::same_as<T, llvm::StringRef> || std::same_as<T, std::string> || std::same_as<T, std::string_view>;

    template <Stringish ValueType>
    void setVersionedString(ParserTypes::VersionedString* p_msg, const ValueType& value) {
        const std::string&                        version_str = Config::getConfig().getVersion();
        ParserTypes::VersionedString_VersionItem* p_version   = p_msg->add_versions();
        p_version->add_source_versions(version_str);
        if constexpr (std::same_as<ValueType, std::string>) {
            p_version->set_value(value);
        }
        else if constexpr (std::same_as<ValueType, std::string_view>) {
            p_version->set_value(std::string(value));
        }
        else {
            p_version->set_value(value.str());
        }
    }

    template <typename MessageType, typename ValueType>
    void setVersioned(MessageType* p_msg, ValueType value) {
        const std::string& version_str = Config::getConfig().getVersion();
        auto*              p_version   = p_msg->add_versions();
        p_version->add_source_versions(version_str);
        p_version->set_value(value);
    }

    inline void setVersionedBool(ParserTypes::VersionedBool* p_msg, const bool value) {
        const std::string& version_str = Config::getConfig().getVersion();
        if (value) {
            p_msg->add_true_versions(version_str);
        }
        else {
            p_msg->add_false_versions(version_str);
        }
    }

    inline void setVersionedUint64List(ParserTypes::VersionedUint64List* p_msg, const std::vector<uint64_t>& value_vec) {
        const std::string& version_str = Config::getConfig().getVersion();
        auto*              p_version   = p_msg->add_versions();
        p_version->add_source_versions(version_str);
        for (const uint64_t value : value_vec) {
            p_version->add_value(value);
        }
    }

} // namespace UEMeta
