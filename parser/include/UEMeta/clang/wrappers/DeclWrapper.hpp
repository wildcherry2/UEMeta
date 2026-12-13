#pragma once
#include <memory>
#include <string>
#include <string_view>

#include "UEMeta/clang/DeclDb.hpp"
#include "TopLevel.pb.h"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/clang/DeclUtility.hpp"
#include "boost/hash2/hash_append.hpp"
#include "clang/AST/ASTConcept.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/QualTypeNames.h"
#include "clang/AST/TypeLoc.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/STLExtras.h"

namespace UEMeta {
    template <WrapableDecl T>
    class DeclWrapper {
    public:
        using WrappedDeclType = T;
        [[nodiscard]] const TemplateContext& getTemplateContext() const { return template_hash.getTemplateContext(); }
    protected:
        // ReSharper disable once CppNonExplicitConvertingConstructor
        DeclWrapper(const T* decl, const std::shared_ptr<google::protobuf::Arena>& arena,
                    TemplateContext enclosing = {}) :
            decl(decl), arena(arena), template_hash(decl, std::move(enclosing)) {}

        void putMetadata(ParserTypes::DeclarationMetadata* metadata, const bool has_identity, std::string_view fqn = "",
                         const Hash&                       decl_id                                                 = {}) const {
            const clang::SourceManager& source_manager = getASTContext().getSourceManager();
            setVersionedString(metadata->mutable_file_path(), source_manager.getFilename(source_manager.getExpansionLoc(decl->getLocation())));
            if (const clang::RawComment* comment = getASTContext().getRawCommentForAnyRedecl(decl)) {
                setVersionedString(metadata->mutable_documentation(), comment->getRawText(source_manager));
            }

            setVersioned(metadata->mutable_occurrence_index(), allocateDeclOccurrence());

            if (has_identity) {
                if (fqn.empty() || fqn == "::") {
                    throw DeclException(decl, "Failed to construct FQN!");
                }

                metadata->set_qualified_name(fqn);

                if (decl_id.a == 0 && decl_id.b == 0) {
                    throw DeclException(decl, "Invalid type_id!");
                }

                decl_id.putProtoHash(metadata->mutable_decl_id());
            }
            else {
                metadata->set_is_anonymous(true);
            }
        }

        [[nodiscard]] clang::PrintingPolicy getPrintingPolicyForDependence(bool is_dependent) const {
            return UEMeta::getPrintingPolicyForDependence(getASTContext(), is_dependent);
        }

        [[nodiscard]] clang::PrintingPolicy getTypePrintingPolicy(clang::QualType type) const {
            return getPrintingPolicyForDependence(type->isInstantiationDependentType());
        }

        /// Serialize template metadata and append its identity fragments in declaration order.
        void putTemplateDetails(
            const clang::TemplateParameterList* declared_params, ParserTypes::TemplateDetails* p_msg, boost::hash2::xxh3_128& hasher,
            const clang::TemplateArgumentList* specialization_args = nullptr, const DeclDb::QueryResult& primary_template_id = {false}) const {
            const auto append_hash = [&hasher](std::string_view str) {
                hasher.update(str.data(), str.size());
            };

            const auto*        function             = llvm::dyn_cast<clang::FunctionDecl>(decl);
            const clang::Expr* trailing_requirement = function ? function->getTrailingRequiresClause().ConstraintExpr : nullptr;
            if ((!declared_params && !specialization_args && !trailing_requirement) || !p_msg) {
                throw DeclException(decl, "Template parameters are not valid!");
            }

            p_msg->set_specialization_kind(getTemplateSpecializationKind());
            const bool* unresolved_primary = get_if<bool>(&primary_template_id);
            if ((!unresolved_primary || *unresolved_primary) && !std::get_if<std::monostate>(&primary_template_id)) {
                putTypeRef(decl->getDeclName().isIdentifier() ? decl->getName().str() : decl->getNameAsString(), primary_template_id,
                           p_msg->mutable_primary_template_decl_id());
            }

            const auto put_generic_type_ref = [](const std::string& type_name, ParserTypes::TypeRef* p_type) {
                if (!type_name.empty()) {
                    setVersionedString(p_type->mutable_type_name(), type_name);
                }
                p_type->set_is_builtin_or_template(true);
            };

            const auto put_constraint = [this, &append_hash](const clang::ConceptReference* constraint, ParserTypes::TemplateParameter* p_param) {
                if (!constraint)
                    return;
                std::string signature;
                llvm::raw_string_ostream os{signature};
                constraint->print(os, getPrintingPolicyForDependence(true));
                // Constrained auto can carry an empty argument list even when no <> was written.
                if (const auto* args = constraint->getTemplateArgsAsWritten();
                    args && args->arguments().empty() && args->getLAngleLoc().isInvalid() && signature.ends_with("<>")) {
                    signature.resize(signature.size() - 2);
                }
                p_param->set_constraint(signature);
                signature.clear();
                template_hash.printConcept(os, *constraint);
                append_hash(std::string_view{" constraint("});
                append_hash(signature);
                append_hash(std::string_view{")"});
            };

            // recursively parses template params through any nested params
            const auto put_params = [&append_hash, &put_generic_type_ref, &put_constraint, &hasher, this](
                                        this auto self, const clang::TemplateParameterList* params, auto* p_details_or_param) -> void {
                append_hash(std::string_view{"<"});

                bool first_parameter = true;
                for (const clang::NamedDecl* param : *params) {
                    if (!first_parameter)
                        append_hash(std::string_view{","});
                    first_parameter = false;
                    ParserTypes::TemplateParameter* p_param = p_details_or_param->add_parameters();
                    const std::string param_name = param->getDeclName().isIdentifier() ? param->getName().str() : param->getNameAsString();

                    if (const auto* type_param = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param)) {
                        p_param->set_kind(type_param->hasTypeConstraint() || type_param->wasDeclaredWithTypename()
                                              ? ParserTypes::TEMPLATE_PARAMETER_KIND_TYPENAME
                                              : ParserTypes::TEMPLATE_PARAMETER_KIND_CLASS);
                        put_generic_type_ref(param_name, p_param->mutable_type());
                        append_hash(std::string_view{"typename"});
                        if (type_param->isParameterPack()) {
                            p_param->set_is_parameter_pack(true);
                            append_hash(std::string_view{"..."});
                        }
                        if (type_param->hasDefaultArgument()) {
                            putDefaultType(type_param->getDefaultArgument().getArgument(), p_param->mutable_default_type());
                        }
                        if (const auto* constraint = type_param->getTypeConstraint()) {
                            put_constraint(constraint->getConceptReference(), p_param);
                        }
                    }
                    else if (const auto* non_type_param = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param)) {
                        p_param->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_NON_TYPE);
                        if (!param_name.empty()) {
                            setVersionedString(p_param->mutable_name(), param_name);
                        }
                        putType(non_type_param->getType(), p_param->mutable_type(), &hasher);
                        if (non_type_param->isParameterPack()) {
                            p_param->set_is_parameter_pack(true);
                            append_hash(std::string_view{"..."});
                        }
                        if (non_type_param->hasDefaultArgument()) {
                            std::string              out;
                            llvm::raw_string_ostream os{out};
                            const auto& argument = non_type_param->getDefaultArgument().getArgument();
                            argument.print(getPrintingPolicyForDependence(argument.isInstantiationDependent()), os, true);
                            setVersionedString(p_param->mutable_value(), out);
                        }
                        if (const auto* type_info = non_type_param->getTypeSourceInfo()) {
                            for (auto location = type_info->getTypeLoc(); !location.isNull(); location = location.getNextTypeLoc()) {
                                if (const auto auto_location = location.getAs<clang::AutoTypeLoc>()) {
                                    put_constraint(auto_location.getConceptReference(), p_param);
                                    break;
                                }
                            }
                        }
                    }
                    else if (const auto* template_param = llvm::dyn_cast<clang::TemplateTemplateParmDecl>(param)) {
                        p_param->set_kind(template_param->wasDeclaredWithTypename()
                                              ? ParserTypes::TEMPLATE_PARAMETER_KIND_TYPENAME_TEMPLATE
                                              : ParserTypes::TEMPLATE_PARAMETER_KIND_CLASS_TEMPLATE);
                        put_generic_type_ref(param_name, p_param->mutable_type());
                        append_hash(std::string_view{"typename"});
                        if (template_param->isParameterPack()) {
                            p_param->set_is_parameter_pack(true);
                            append_hash(std::string_view{"..."});
                        }
                        if (template_param->hasDefaultArgument()) {
                            putDefaultType(template_param->getDefaultArgument().getArgument(), p_param->mutable_default_type());
                        }
                        const auto* nested_params = template_param->getTemplateParameters();
                        template_hash.withParameterScope(nested_params, [&] {
                            self(nested_params, p_param);
                            if (const auto* requirement = nested_params->getRequiresClause()) {
                                std::string signature = " requires (";
                                llvm::raw_string_ostream os{signature};
                                template_hash.printExpression(os, requirement);
                                os << ')';
                                append_hash(signature);
                            }
                        });
                    }
                }
                append_hash(std::string_view{">"});
            };

            if (declared_params) {
                put_params(declared_params, p_msg);
            }
            else if (specialization_args) {
                append_hash(std::string_view{"<>"});
            }

            if (specialization_args) {
                const auto print_argument = [this](const clang::TemplateArgument& argument, bool for_hash = false) {
                    std::string              out;
                    llvm::raw_string_ostream os{out};
                    if (for_hash)
                        template_hash.printArgument(os, argument);
                    else
                        argument.print(getPrintingPolicyForDependence(argument.isInstantiationDependent()), os, true);
                    return out;
                };

                const auto get_carried_generic = [](const clang::TemplateArgument& pattern) -> const clang::NamedDecl* {
                    switch (pattern.getKind()) {
                        case clang::TemplateArgument::Type: {
                            const clang::QualType type = pattern.getAsType();
                            if (const auto* type_param = type->getAsCanonical<clang::TemplateTypeParmType>()) {
                                return type_param->getDecl();
                            }
                            return nullptr;
                        }
                        case clang::TemplateArgument::Expression: {
                            const clang::Expr* expression = pattern.getAsExpr()->IgnoreParenImpCasts();
                            if (const auto* decl_ref = llvm::dyn_cast<clang::DeclRefExpr>(expression)) {
                                return llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(decl_ref->getDecl());
                            }
                            return nullptr;
                        }
                        case clang::TemplateArgument::Template:
                        case clang::TemplateArgument::TemplateExpansion:
                            return llvm::dyn_cast_or_null<clang::TemplateTemplateParmDecl>(
                                pattern.getAsTemplateOrTemplatePattern().getAsTemplateDecl());
                        default:
                            return nullptr;
                    }
                };

                bool first_argument = true;
                const auto put_specialization_argument = [&](this auto self, const clang::TemplateArgument& argument) -> void {
                    if (argument.getKind() == clang::TemplateArgument::Null) {
                        throw DeclException(decl, "Encountered a null template specialization argument!");
                    }

                    if (argument.getKind() == clang::TemplateArgument::Pack) {
                        for (const clang::TemplateArgument& pack_element : argument.pack_elements()) {
                            self(pack_element);
                        }
                        return;
                    }

                    // Packs are flattened above; only emitted arguments need separators.
                    if (!first_argument)
                        append_hash(std::string_view{","});
                    first_argument = false;
                    auto* p_param = p_msg->add_specialized_parameters();
                    const bool is_parameter_pack = argument.isPackExpansion();
                    if (is_parameter_pack)
                        p_param->set_is_parameter_pack(true);
                    const auto pattern = is_parameter_pack ? argument.getPackExpansionPattern() : argument;
                    const auto* generic = get_carried_generic(pattern);
                    const bool is_type = argument.getKind() == clang::TemplateArgument::Type;
                    const bool is_template = argument.getKind() == clang::TemplateArgument::Template ||
                                             argument.getKind() == clang::TemplateArgument::TemplateExpansion;

                    if (generic || ((is_type || is_template) && argument.isDependent())) {
                        p_param->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_SPEC_GENERIC);
                        if (is_type) {
                            const auto type = pattern.getAsType();
                            put_generic_type_ref(generic && !type.hasQualifiers()
                                                     ? generic->getNameAsString()
                                                     : clang::TypeName::getFullyQualifiedName(type, getASTContext(), getTypePrintingPolicy(type), true),
                                                 p_param->mutable_type());
                            append_hash(template_hash.getTypeHash(type));
                        }
                        else {
                            put_generic_type_ref(generic ? generic->getNameAsString() : print_argument(pattern), p_param->mutable_type());
                            append_hash(print_argument(pattern, true));
                        }
                    }
                    else if (is_type) {
                        p_param->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE);
                        putType(pattern.getAsType(), p_param->mutable_type(), &hasher);
                    }
                    else if (is_template) {
                        p_param->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TEMPLATE);
                        putTemplateRef(argument, p_param->mutable_type());
                        append_hash(print_argument(pattern, true));
                    }
                    else {
                        p_param->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_VALUE);
                        setVersionedString(p_param->mutable_value(), print_argument(argument));
                        append_hash(print_argument(pattern, true));
                    }
                    if (is_parameter_pack)
                        append_hash(std::string_view{"..."});
                };

                const auto arguments = specialization_args->asArray();
                append_hash(std::string_view{"<"});
                for (const clang::TemplateArgument& argument : arguments) {
                    put_specialization_argument(argument);
                }
                append_hash(std::string_view{">"});

                // For a function template with multiple packs, the flattened list needs the size of each pack.
                const auto is_pack = [](const clang::TemplateArgument& argument) { return argument.getKind() == clang::TemplateArgument::Pack; };
                const auto pack_count = llvm::count_if(arguments, is_pack);
                if (pack_count > 1) {
                    append_hash(std::string_view{" packs "});
                    boost::hash2::hash_append(hasher, boost::hash2::little_endian_flavor{}, static_cast<uint64_t>(pack_count));
                    for (const auto& argument : arguments) {
                        if (is_pack(argument))
                            boost::hash2::hash_append(hasher, boost::hash2::little_endian_flavor{}, static_cast<uint64_t>(argument.pack_size()));
                    }
                }
            }
            else if (declared_params) {
                append_hash(std::string_view{"<>"});
            }

            const clang::Expr* head_requirement = declared_params ? declared_params->getRequiresClause() : nullptr;
            if (head_requirement || trailing_requirement) {
                const auto print_requirement = [&](bool for_hash) {
                    std::string requirement;
                    llvm::raw_string_ostream os{requirement};
                    const auto print = [&](const clang::Expr* expression) {
                        if (for_hash)
                            template_hash.printExpression(os, expression);
                        else
                            expression->printPretty(os, nullptr, getPrintingPolicyForDependence(expression->isInstantiationDependent()));
                    };
                    // A function can have both clauses; preserve their conjunction and precedence.
                    if (head_requirement && trailing_requirement) {
                        os << '(';
                        print(head_requirement);
                        os << ") && (";
                        print(trailing_requirement);
                        os << ')';
                    }
                    else {
                        print(head_requirement ? head_requirement : trailing_requirement);
                    }
                    return requirement;
                };
                p_msg->set_requirement(print_requirement(false));
                append_hash(std::string_view{" requires "});
                append_hash(print_requirement(true));
            }
        }

        // Populates a TypeRef with the given type_name and QueryResult
        void putTypeRef(const std::string& type_name, const DeclDb::QueryResult& result, ParserTypes::TypeRef* p_ref) const {
            if (std::get_if<std::monostate>(&result)) {
                throw DeclException(decl, "DeclDb query returned std::monostate!");
            }

            setVersionedString(p_ref->mutable_type_name(), type_name);
            if (const Hash* hash_ptr = get_if<Hash>(&result)) {
                hash_ptr->putProtoHash(p_ref->mutable_decl_id());
            }
            else if (const uint64_t* fwd_ptr = get_if<uint64_t>(&result)) {
                p_ref->set_forward_decl_index(*fwd_ptr);
            }
            else if (const llvm::StringRef* header_ptr = get_if<llvm::StringRef>(&result)) {
                p_ref->set_header(header_ptr->str());
            }
            else if (const bool* implicit_ptr = get_if<bool>(&result)) {
                p_ref->set_is_builtin_or_template(*implicit_ptr);
            }
        }

        // Versioned references track each identity field independently.
        void putTypeRef(const std::string& type_name, const DeclDb::QueryResult& result, ParserTypes::VersionedTypeRef* p_ref) const {
            if (std::get_if<std::monostate>(&result)) {
                throw DeclException(decl, "DeclDb query returned std::monostate!");
            }

            setVersionedString(p_ref->mutable_type_name(), type_name);
            if (const Hash* hash_ptr = get_if<Hash>(&result)) {
                auto* version = p_ref->mutable_decl_id()->add_versions();
                version->add_source_versions(Config::getConfig().getVersion());
                hash_ptr->putProtoHash(version->mutable_value());
            }
            else if (const uint64_t* fwd_ptr = get_if<uint64_t>(&result)) {
                setVersioned(p_ref->mutable_forward_decl_index(), *fwd_ptr);
            }
            else if (const llvm::StringRef* header_ptr = get_if<llvm::StringRef>(&result)) {
                setVersionedString(p_ref->mutable_header(), *header_ptr);
            }
            else if (const bool* implicit_ptr = get_if<bool>(&result)) {
                setVersionedBool(p_ref->mutable_is_builtin_or_template(), *implicit_ptr);
            }
        }

        [[nodiscard]] clang::ASTContext& getASTContext() const { return decl->getASTContext(); }

        const T*                                 decl;
        std::shared_ptr<google::protobuf::Arena> arena;
        TemplateHashPrinter                     template_hash;

    private:
        [[nodiscard]] ParserTypes::TemplateSpecializationKind getTemplateSpecializationKind() const {
            // Record wrappers accept C records too, so recover C++ template information dynamically.
            clang::TemplateSpecializationKind kind = clang::TSK_Undeclared;
            if constexpr (std::same_as<T, clang::RecordDecl>) {
                if (const auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(decl)) {
                    kind = cxx->getTemplateSpecializationKind();
                }
            }
            else if constexpr (TemplateSpecializableDeclType<T>) {
                kind = decl->getTemplateSpecializationKind();
            }

            switch (kind) {
                case clang::TSK_Undeclared:
                    return ParserTypes::TEMPLATE_SPECIALIZATION_NONE;
                case clang::TSK_ImplicitInstantiation:
                    return ParserTypes::TEMPLATE_SPECIALIZATION_IMPLICIT;
                case clang::TSK_ExplicitSpecialization:
                    return ParserTypes::TEMPLATE_SPECIALIZATION_EXPLICIT;
                case clang::TSK_ExplicitInstantiationDeclaration:
                    return ParserTypes::TEMPLATE_SPECIALIZATION_EXPLICIT_INSTANTIATION_DECLARATION;
                case clang::TSK_ExplicitInstantiationDefinition:
                    return ParserTypes::TEMPLATE_SPECIALIZATION_EXPLICIT_INSTANTIATION_DEFINITION;
                default:
                    throw DeclException(decl, "Unknown template specialization kind!");
            }
        }

        template <typename Ref>
            requires (std::same_as<Ref, ParserTypes::TypeRef> || std::same_as<Ref, ParserTypes::VersionedTypeRef>)
        void putTemplateRef(const clang::TemplateArgument& argument, Ref* p_ref) const {
            if (argument.getKind() != clang::TemplateArgument::Template && argument.getKind() != clang::TemplateArgument::TemplateExpansion) {
                throw DeclException(decl, "Template argument is not a template name!");
            }

            const clang::TemplateName  template_name = argument.getAsTemplateOrTemplatePattern();
            const clang::TemplateDecl* template_decl = template_name.getAsTemplateDecl();
            std::string                fqn;
            if (!argument.isDependent() && template_decl) {
                llvm::raw_string_ostream os{fqn};
                putContextFQN(os, template_decl);
                template_decl->printName(os, getASTContext().getPrintingPolicy());
            }
            else {
                // Parameters and dependent names retain their own qualifiers, not the declaration's enclosing scope.
                llvm::raw_string_ostream os{fqn};
                template_name.print(os, getPrintingPolicyForDependence(argument.isInstantiationDependent()));
            }

            const DeclDb::QueryResult result = argument.isDependent()
                                                   ? DeclDb::QueryResult{true}
                                                   : DeclDb::queryDeclIdentity(template_decl ? template_decl->getTemplatedDecl() : nullptr);
            putTypeRef(fqn, result, p_ref);
        }

        void putDefaultType(const clang::TemplateArgument& def, ParserTypes::VersionedTypeRef* p_def) const {
            if (def.getKind() == clang::TemplateArgument::Type) {
                return putType(def.getAsType(), p_def);
            }
            if (def.getKind() == clang::TemplateArgument::Template || def.getKind() == clang::TemplateArgument::TemplateExpansion) {
                return putTemplateRef(def, p_def);
            }

            std::string              out;
            llvm::raw_string_ostream os{out};
            def.print(getPrintingPolicyForDependence(def.isInstantiationDependent()), os, true);
            putTypeRef(out, DeclDb::QueryResult{true}, p_def);
        }

        template <typename Ref>
            requires (std::same_as<Ref, ParserTypes::TypeRef> || std::same_as<Ref, ParserTypes::VersionedTypeRef>)
        void putType(const clang::QualType type, Ref* p_def, boost::hash2::xxh3_128* hasher = nullptr) const {
            const bool is_dependent = type->isDependentType();
            auto policy = getTypePrintingPolicy(type);
            if (!is_dependent)
                policy.FullyQualifiedName = false; // Preserve the qualifiers supplied by TypeName.
            std::string fqn = is_dependent ? type.getAsString(policy)
                                          : clang::TypeName::getFullyQualifiedName(type, getASTContext(), policy, true);
            if (hasher) {
                const std::string fragment = template_hash.getTypeHash(type);
                hasher->update(fragment.data(), fragment.size());
            }
            // DeclDb resolves generated instantiations to the source template/specialization declaration.
            const DeclDb::QueryResult result = DeclDb::queryType(type);
            putTypeRef(fqn, result, p_def);
        }
    };
} // namespace UEMeta
