#include "UEMeta/clang/wrappers/VarDeclWrapper.hpp"
#include "UEMeta/clang/DeclDb.hpp"
#include "UEMeta/clang/DeclUtility.hpp"
#include "UEMeta/clang/wrappers/EnumDeclWrapper.hpp"
#include "UEMeta/clang/wrappers/RecordDeclWrapper.hpp"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/utility/Serializer.hpp"
#include "clang/AST/DeclTemplate.h"

ParserTypes::TLGlobalVariableDeclaration* UEMeta::VarDeclWrapper::toIntermediateRepresentation() const {
    const auto        out_msg = google::protobuf::Arena::Create<ParserTypes::TLGlobalVariableDeclaration>(arena.get());
    const std::string fqn     = computeFQN();

    // takes care of DeclarationMetadata, TemplateDetails, and type_ref
    const Hash decl_id = computeDeclIdWithTemplateDetailsAndType(fqn, out_msg);
    putMetadata(out_msg->mutable_metadata(), true, fqn, decl_id);
    if (!decl->isCXXClassMember()) {
        DeclDb::addDeclIdentity(decl, decl_id);
    }

    setVersioned(out_msg->mutable_storage_class(), decl->getTLSKind() != clang::VarDecl::TLS_None ? ParserTypes::VAR_STORAGE_CLASS_THREAD_LOCAL
                                                   : decl->getStorageClass() == clang::SC_Static  ? ParserTypes::VAR_STORAGE_CLASS_STATIC
                                                   : decl->getStorageClass() == clang::SC_Extern && decl->isExternC()
                                                       ? ParserTypes::VAR_STORAGE_CLASS_EXTERN_C
                                                   : decl->getStorageClass() == clang::SC_Extern ? ParserTypes::VAR_STORAGE_CLASS_EXTERN
                                                                                                 : ParserTypes::VAR_STORAGE_CLASS_UNSPECIFIED);

    setVersioned(out_msg->mutable_constant_evaluation_kind(),
                 decl->isConstexpr() ? ParserTypes::CONSTANT_EVALUATION_CONSTEXPR : ParserTypes::CONSTANT_EVALUATION_NONE);

    if (const auto* initializer = decl->getInit()) {
        std::string              out;
        llvm::raw_string_ostream os(out);
        initializer->printPretty(os, nullptr, getPrintingPolicyForDependence(initializer->isInstantiationDependent()));
        setVersionedString(out_msg->mutable_default_value(), out);
    }

    return out_msg;
}

void UEMeta::VarDeclWrapper::toFile() const { return toFile(toIntermediateRepresentation(), arena); }

void UEMeta::VarDeclWrapper::toFile(const ParserTypes::TLGlobalVariableDeclaration* ir, const std::shared_ptr<google::protobuf::Arena>& arena) {
    Serializer::getSerializer().saveToFile(ir, arena);
}

void UEMeta::VarDeclWrapper::toString(const ParserTypes::TLGlobalVariableDeclaration* ir, std::string& out) {
    Serializer::getSerializer().saveToString(ir, out);
}

std::string UEMeta::VarDeclWrapper::computeFQN() const {
    std::string              out{};
    llvm::raw_string_ostream os{out};
    putContextFQN(os, decl);
    decl->printName(os);
    return out;
}

UEMeta::Hash UEMeta::VarDeclWrapper::computeDeclIdWithTemplateDetailsAndType(std::string_view                          fqn,
                                                                             ParserTypes::TLGlobalVariableDeclaration* p_msg) const {
    boost::hash2::xxh3_128 hasher;
    std::string hash_fqn(fqn);
    if (template_hash.hasTemplateParameters() && !decl->getDeclContext()->isFileContext()) {
        hash_fqn.clear();
        llvm::raw_string_ostream os{hash_fqn};
        template_hash.printContext(os, decl);
        decl->printName(os);
    }
    hasher.update(hash_fqn.data(), hash_fqn.size());

    const clang::VarTemplateDecl* described_template     = decl->getDescribedVarTemplate();
    const auto*                   specialization         = llvm::dyn_cast<clang::VarTemplateSpecializationDecl>(decl);
    const auto*                   partial_specialization = llvm::dyn_cast<clang::VarTemplatePartialSpecializationDecl>(decl);

    {
        const clang::QualType declared_type = decl->getType(); // this should always be what we print for the type's type_name
        // Let DeclDb resolve instantiations to their source template/specialization declaration.
        clang::QualType underlying;
        const auto      type_query = DeclDb::queryType(declared_type, &underlying);
        if (get_if<std::monostate>(&type_query)) {
            throw DeclException(decl, "Failed to query global variable type (exception)!");
        }
        ParserTypes::VersionedTypeRefOrAnon* type_ref_or_anon = p_msg->mutable_type_ref();

        // Use DeclDb's unwrapped type to embed unnamed definitions in the variable's arena.
        if (auto* tag = underlying.isNull() ? nullptr : underlying->getAsTagDecl();
            tag && !tag->hasNameForLinkage() && tag->isEmbeddedInDeclarator() && !tag->isFreeStanding()) {
            if (auto* record = llvm::dyn_cast_or_null<clang::RecordDecl>(tag->getDefinition())) {
                DeclDb::addDeclarationAsVisited(record);
            const auto  result = RecordDeclWrapper(record, arena, getTemplateContext()).toIntermediateRepresentation();
                const auto* nested = std::get_if<ParserTypes::TLRecordDeclaration*>(&result);
                if (!nested)
                    throw DeclException(decl, "An embedded anonymous record did not produce a record!");
                type_ref_or_anon->set_allocated_anon_record(*nested);
            }
            else if (auto* enumeration = llvm::dyn_cast_or_null<clang::EnumDecl>(tag->getDefinition())) {
                DeclDb::addDeclarationAsVisited(enumeration);
            const auto  result = EnumDeclWrapper(enumeration, arena, getTemplateContext()).toIntermediateRepresentation();
                const auto* nested = std::get_if<ParserTypes::TLEnumDeclaration*>(&result);
                if (!nested)
                    throw DeclException(decl, "An embedded anonymous enum did not produce an enum!");
                type_ref_or_anon->set_allocated_anon_enum(*nested);
            }
        }

        std::string type_name = clang::TypeName::getFullyQualifiedName(declared_type, getASTContext(), getTypePrintingPolicy(declared_type), true);
        if (!type_ref_or_anon->has_anon_record() && !type_ref_or_anon->has_anon_enum()) {
            putTypeRef(type_name, type_query, type_ref_or_anon->mutable_type_ref());
        }
        if (described_template || specialization) [[unlikely]] {
            const auto hash_type = template_hash.getTypeHash(declared_type.getCanonicalType());
            hasher.update("-", 1);
            hasher.update(hash_type.data(), hash_type.size());
        }
    }

    const clang::TemplateParameterList* declared_params     = described_template       ? described_template->getTemplateParameters()
                                                              : partial_specialization ? partial_specialization->getTemplateParameters()
                                                                                       : nullptr;
    const clang::TemplateArgumentList*  specialization_args = specialization ? &specialization->getTemplateArgs() : nullptr;

    if (declared_params || specialization_args) [[unlikely]] {
        const DeclDb::QueryResult resolved_primary_template =
            specialization ? DeclDb::queryDeclIdentity(specialization->getSpecializedTemplate()->getTemplatedDecl()) : DeclDb::QueryResult{false};

        putTemplateDetails(declared_params, p_msg->mutable_template_details(), hasher, specialization_args, resolved_primary_template);
    }

    return Hash{hasher};
}
