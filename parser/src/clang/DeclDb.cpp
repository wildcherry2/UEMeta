#include "UEMeta/clang/DeclDb.hpp"

#include <utility>
#include <vector>

#include "UEMeta/Cli.hpp"
#include "CLI/ConfigFwd.hpp"
#include "UEMeta/clang/wrappers/EnumDeclWrapper.hpp"
#include "UEMeta/clang/wrappers/FunctionDeclWrapper.hpp"
#include "UEMeta/clang/wrappers/RecordDeclWrapper.hpp"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/clang/DeclUtility.hpp"
#include "UEMeta/utility/Serializer.hpp"
#include "UEMeta/clang/wrappers/VarDeclWrapper.hpp"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/QualTypeNames.h"
#include "clang/AST/Type.h"
#include "clang/Basic/FileManager.h"
#include "clang/Lex/PreprocessingRecord.h"
#include "clang/Sema/Sema.h"
#include "google/protobuf/util/json_util.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/Path.h"

llvm::DenseMap<const clang::Decl*, UEMeta::Hash>                UEMeta::DeclDb::decl_to_identity_map;
absl::flat_hash_map<UEMeta::Hash, const clang::Decl*>           UEMeta::DeclDb::identity_to_decl_map;
llvm::DenseMap<const clang::Decl*, llvm::SmallVector<uint64_t>> UEMeta::DeclDb::decl_to_forward_decl_occurrence_map;
llvm::DenseSet<const clang::Decl*>                              UEMeta::DeclDb::visited_decls;

namespace {
    llvm::DenseMap<const clang::Decl*, UEMeta::TemplateContext> deferred_template_contexts;
    clang::PreprocessingRecord* preprocessing_record = nullptr;
    std::vector<clang::QualType> pending_types;
}

static bool isDeclInFunctionOrMethod(const clang::Decl* decl);
static bool isDeclInSystemOrStdHeader(const clang::Decl* decl);
static bool isOutsideWhitelist(const clang::Decl* decl);

static bool isExternalDecl(const clang::Decl* decl) {
    return isDeclInSystemOrStdHeader(decl) || isOutsideWhitelist(decl);
}

template <UEMeta::TagDeclDerived T>
static bool isTagAnonymousAndEmbedded(const T* decl) {
    if (!decl)
        return false;
    return decl->getName().empty() && decl->getTypedefNameForAnonDecl() == nullptr && decl->isEmbeddedInDeclarator() && !decl->isFreeStanding();
}

template <UEMeta::TemplateSpecializableDeclType T>
static bool isImplicitSpec(const T* decl) {
    if (!decl)
        return false;
    return decl->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation;
}

template <typename T>
concept TopLevelWrapper = std::same_as<UEMeta::EnumDeclWrapper, T>
                          || std::same_as<UEMeta::FunctionDeclWrapper<>, T>
                          || std::same_as<UEMeta::RecordDeclWrapper, T>
                          || std::same_as<UEMeta::VarDeclWrapper, T>;

template <TopLevelWrapper T>
static void serialize(const typename T::WrappedDeclType* decl) {
    const auto arena = std::make_shared<google::protobuf::Arena>();
    const auto deferred = deferred_template_contexts.find(decl);
    UEMeta::TemplateContext enclosing = deferred == deferred_template_contexts.end() ? UEMeta::TemplateContext{} : std::move(deferred->second);
    if (deferred != deferred_template_contexts.end())
        deferred_template_contexts.erase(deferred);
    auto ir = T(decl, arena, std::move(enclosing)).toIntermediateRepresentation();
    if (UEMeta::Config::getConfig().getMode() == UEMeta::Config::Mode::Repl) {
        std::string out;
        T::toString(ir, out);
        std::cout << out << std::endl;
    }
    if (!UEMeta::Config::getConfig().getOutputDirectory().isEmptyPath()) {
        T::toFile(std::move(ir), arena);
    }
}

void UEMeta::DeclDb::deferTemplateContext(const clang::Decl* decl, const TemplateContext& enclosing) {
    deferred_template_contexts.try_emplace(decl, enclosing);
}

void UEMeta::DeclDb::setPreprocessingRecord(clang::PreprocessingRecord* record) {
    preprocessing_record = record;
}

static llvm::StringRef getIncludePath(const clang::SourceManager& sm, clang::FileID file_id) {
    const auto loc = sm.getExpansionLoc(sm.getIncludeLoc(file_id));
    if (loc.isInvalid())
        return {};

    const auto [including_file, offset] = sm.getDecomposedLoc(loc);
    if (!sm.getFileEntryRefForID(including_file))
        return {};
    const auto buffer = sm.getBufferDataOrNone(including_file);
    if (buffer) {
        const auto text = buffer->substr(offset);
        if (text.starts_with('"') || text.starts_with('<')) {
            const auto close = text.front() == '"' ? '"' : '>';
            const auto line = text.drop_front().take_until([](char ch) { return ch == '\r' || ch == '\n'; });
            if (const auto end = line.find(close); end != llvm::StringRef::npos)
                return line.take_front(end);
        }
    }

    // At a macro expansion the source contains the macro invocation. Clang records the resolved spelling.
    if (preprocessing_record) {
        auto start = loc;
        if (buffer) {
            // A function-like macro can put the include location at its closing parenthesis.
            auto before = buffer->take_front(offset);
            auto newline = before.find_last_of("\r\n");
            while (newline != llvm::StringRef::npos && before.take_front(newline).rtrim(" \t\r").ends_with('\\')) {
                before = before.take_front(newline).rtrim("\r");
                newline = before.find_last_of("\r\n");
            }
            const auto line_offset = newline == llvm::StringRef::npos ? 0 : static_cast<int>(newline + 1);
            start = sm.getLocForStartOfFile(including_file).getLocWithOffset(line_offset);
        }
        for (auto* entity : preprocessing_record->getPreprocessedEntitiesInRange({start, loc})) {
            if (const auto* include = llvm::dyn_cast_or_null<clang::InclusionDirective>(entity);
                include && sm.getFileID(include->getSourceRange().getBegin()) == including_file)
                return include->getFileName();
        }
    }
    return {};
}

void UEMeta::DeclDb::addDeclIdentity(const clang::Decl* decl, const Hash& hash) {
    if (!decl)
        throw DeclException(decl, "Can't addDeclIdentity with null Decl pointer!");
    const auto [it, inserted] = decl_to_identity_map.insert({decl->getCanonicalDecl(), hash});
    if (!inserted) {
        if (it->second != hash) {
            throw DeclException(decl, "Tried to assign a different hash to an already hashed declaration!");
        }
        visited_decls.insert(decl);
        return;
    }
    if (auto result = identity_to_decl_map.insert({hash, decl}); !result.second) {
        const auto* related = result.first->second;
        decl_to_identity_map.erase(it);
        throw DeclException(decl, related, "Hash collision in identity_to_decl_map for hash ({}, {})", hash.a, hash.b);
    }
    visited_decls.insert(decl);
}

void UEMeta::DeclDb::queryDeclIdentityFields(const clang::Decl* decl, ParserTypes::TypeRef& ref) {
    try {
        if (!decl) {
            ref.set_is_unknown(true);
            return;
        }
        if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
            if (const auto* definition = function->getDefinition())
                decl = definition;
        }
        else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(decl)) {
            if (const auto* definition = variable->getDefinition())
                decl = definition;
        }
        if (const auto decl_hash_it = decl_to_identity_map.find(decl->getCanonicalDecl()); decl_hash_it != decl_to_identity_map.end()) {
            decl_hash_it->second.putProtoHash(ref.mutable_decl_id());
            return;
        }

        const bool is_system = isDeclInSystemOrStdHeader(decl);
        if (is_system || isOutsideWhitelist(decl)) {
            const auto& sm = decl->getASTContext().getSourceManager();
            const auto loc = is_system ? sm.getSpellingLoc(decl->getLocation()) : sm.getExpansionLoc(decl->getLocation());
            const auto file_id = sm.getFileID(loc);
            if (const auto file = sm.getFileEntryRefForID(file_id)) {
                const auto include = getIncludePath(sm, file_id);
                const auto header = include.empty() ? llvm::sys::path::filename(file->getName()) : include;
                ref.set_header(header.data(), header.size());
            }
            else {
                ref.set_is_unknown(true);
            }
            return;
        }

        if (const auto fwd = decl_to_forward_decl_occurrence_map.find(decl); fwd != decl_to_forward_decl_occurrence_map.end())
            ref.set_forward_decl_index(fwd->second.back());
        else
            ref.set_is_unknown(true);
    }
    catch (...) {
        ref.clear_id();
    }
}

const clang::Decl* UEMeta::DeclDb::queryDecl(const Hash& hash) {
    if (!hash)
        return nullptr;
    const auto decl_it = identity_to_decl_map.find(hash);
    if (decl_it == identity_to_decl_map.end())
        return nullptr;
    return decl_it->second;
}

void UEMeta::DeclDb::queryTypeIdentity(clang::QualType type, ParserTypes::TypeRef& ref, clang::QualType* unwrapped_type) {
    if (unwrapped_type)
        *unwrapped_type = {};
    try {
        // Resolve aliases, then strip structural layers that have no declaration identity.
        // Callers keep the original QualType for spelling; only this lookup peels Node*[N] to Node.
        if (type.isNull()) {
            ref.set_is_unknown(true);
            return;
        }
        type = type.getCanonicalType();
        while (true) {
            if (type->isPointerType() || type->isReferenceType()) {
                type = type->getPointeeType();
            }
            else if (const auto* array = llvm::dyn_cast<clang::ArrayType>(type.getTypePtr())) {
                type = array->getElementType();
            }
            else
                break;
        }
        if (unwrapped_type)
            *unwrapped_type = type;

        // Select the source declaration BEFORE querying: a generated instantiation is never
        // a reference target, even if it happens to have a registered hash. Clang's tag
        // conversion already prefers the definition, matching the forward-occurrence keys.
        if (const auto* target = type->getAsTagDecl()) {
            const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(target);
            if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(target)) {
                // The pattern is the primary record or selected partial specialization, not
                // necessarily the primary. Written primary/partial/explicit specializations
                // have no instantiation pattern and retain their own declaration identity.
                // Explicit instantiations also refer to their pattern; they are not explicit specializations.
                if (const auto* pattern = record->getTemplateInstantiationPattern()) {
                    target = pattern->getDefinitionOrSelf();
                }
                else if (specialization && !llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(specialization) &&
                         specialization->getSpecializationKind() == clang::TSK_Undeclared) {
                    const auto* primary = specialization->getSpecializedTemplate()->getTemplatedDecl()->getDefinitionOrSelf();
                    if (isExternalDecl(primary)) {
                        queryDeclIdentityFields(primary, ref);
                        return;
                    }
                    if (specialization->isInvalidDecl()) {
                        ref.set_is_unknown(true);
                        return;
                    }
                    target = nullptr;
                }
            }
            else if (const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(target)) {
                // Enums instantiated as members of class templates likewise refer to the source enum.
                if (const auto* pattern = enumeration->getTemplateInstantiationPattern()) {
                    target = pattern->getDefinitionOrSelf();
                }
            }

            queryDeclIdentityFields(target, ref);
            if (!ref.is_unknown())
                return;

            // The pattern may be unselected or its declaration may occur later in the walk.
            if (specialization && target != specialization && !type->isDependentType()) {
                ref.set_late_decl_index(pending_types.size());
                pending_types.push_back(type);
                return;
            }
        }

        // Classify types without a known declaration only after identity lookup, so dependent
        // record identities are not hidden by the generic builtin/template marker.
        if (type->isBuiltinType() || type->isDependentType() || type->isTemplateTypeParmType())
            ref.set_is_builtin_or_template(true);
        else
            ref.set_is_unknown(true);
    }
    catch (...) {
        ref.clear_id();
    }
}

static bool putVersionedIdentity(const ParserTypes::TypeRef& identity, ParserTypes::VersionedTypeRef& ref) {
    ref.clear_decl_id();
    ref.clear_forward_decl_index();
    ref.clear_header();
    ref.clear_is_builtin_or_template();
    ref.clear_is_unknown();
    ref.clear_late_decl_index();

    using ParserTypes::TypeRef;
    switch (identity.id_case()) {
        case TypeRef::kDeclId: {
            auto* version = ref.mutable_decl_id()->add_versions();
            version->add_source_versions(UEMeta::Config::getConfig().getVersion());
            *version->mutable_value() = identity.decl_id();
            break;
        }
        case TypeRef::kForwardDeclIndex:
            UEMeta::setVersioned(ref.mutable_forward_decl_index(), identity.forward_decl_index());
            break;
        case TypeRef::kHeader:
            UEMeta::setVersionedString(ref.mutable_header(), identity.header());
            break;
        case TypeRef::kIsBuiltinOrTemplate:
            UEMeta::setVersionedBool(ref.mutable_is_builtin_or_template(), identity.is_builtin_or_template());
            break;
        case TypeRef::kIsUnknown:
            UEMeta::setVersionedBool(ref.mutable_is_unknown(), identity.is_unknown());
            break;
        case TypeRef::kLateDeclIndex:
            UEMeta::setVersioned(ref.mutable_late_decl_index(), identity.late_decl_index());
            break;
        case TypeRef::ID_NOT_SET:
            return false;
    }
    return true;
}

template <typename Ref>
static void fillTypeName(clang::QualType type, const clang::ASTContext& context, Ref& ref) {
    if (ref.has_type_name() || type.isNull())
        return;

    const auto policy = UEMeta::getPrintingPolicyForDependence(context, type->isInstantiationDependentType());
    UEMeta::setVersionedString(ref.mutable_type_name(), clang::TypeName::getFullyQualifiedName(type, context, policy, true));
}

template <typename Ref>
static void fillDeclName(const clang::Decl* decl, Ref& ref) {
    if (ref.has_type_name())
        return;

    const auto* named = llvm::dyn_cast_or_null<clang::NamedDecl>(decl);
    if (!named || !named->getDeclName())
        return;

    const auto& context = decl->getASTContext();
    if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(named)) {
        fillTypeName(context.getCanonicalTagType(tag), context, ref);
        return;
    }

    std::string name;
    llvm::raw_string_ostream out(name);
    named->printQualifiedName(out, context.getPrintingPolicy());
    if (!name.empty())
        UEMeta::setVersionedString(ref.mutable_type_name(), name);
}

bool UEMeta::DeclDb::queryDeclIdentity(const clang::Decl* decl, ParserTypes::TypeRef& ref) {
    queryDeclIdentityFields(decl, ref);
    if (ref.id_case() == ParserTypes::TypeRef::ID_NOT_SET)
        return false;
    fillDeclName(decl, ref);
    return true;
}

bool UEMeta::DeclDb::queryDeclIdentity(const clang::Decl* decl, ParserTypes::VersionedTypeRef& ref) {
    ParserTypes::TypeRef identity;
    queryDeclIdentityFields(decl, identity);
    if (!putVersionedIdentity(identity, ref))
        return false;
    fillDeclName(decl, ref);
    return true;
}

bool UEMeta::DeclDb::queryType(clang::QualType type, const clang::ASTContext& context, ParserTypes::TypeRef& ref,
                              clang::QualType* unwrapped_type) {
    queryTypeIdentity(type, ref, unwrapped_type);
    if (ref.id_case() == ParserTypes::TypeRef::ID_NOT_SET)
        return false;
    fillTypeName(type, context, ref);
    return true;
}

bool UEMeta::DeclDb::queryType(clang::QualType type, const clang::ASTContext& context, ParserTypes::VersionedTypeRef& ref,
                              clang::QualType* unwrapped_type) {
    ParserTypes::TypeRef identity;
    queryTypeIdentity(type, identity, unwrapped_type);
    if (!putVersionedIdentity(identity, ref))
        return false;
    fillTypeName(type, context, ref);
    return true;
}

static bool isOutsideWhitelist(const clang::Decl* decl) {
    if (!decl)
        return false;
    const auto& roots = UEMeta::Config::getConfig().getWhitelistSubpaths();
    if (roots.empty())
        return false;

    const auto& sm = decl->getASTContext().getSourceManager();
    const auto file = sm.getFileEntryRefForID(sm.getFileID(sm.getExpansionLoc(decl->getLocation())));
    if (!file)
        return true;

    const auto real_path = file->getFileEntry().tryGetRealPathName();
    llvm::SmallString<256> source{real_path.empty() ? file->getName() : real_path};
    sm.getFileManager().makeAbsolutePath(source, /*Canonicalize=*/true);

    for (const auto& root : roots) {
        // Include the directory separator so sibling directory names cannot match.
        auto prefix = root.u8string();
        constexpr auto separator = static_cast<char8_t>(std::filesystem::path::preferred_separator);
        if (prefix.back() != separator)
            prefix.push_back(separator);
        const llvm::StringRef directory{reinterpret_cast<const char*>(prefix.data()), prefix.size()};
        if (llvm::sys::path::replace_path_prefix(source, directory, {}))
            return false;
    }
    return true;
}

void UEMeta::DeclDb::serializeIfNeeded(clang::EnumDecl* decl) {
    try {
        if (!decl)
            return;
        if (visited_decls.contains(decl))
            return;
        visited_decls.insert(decl);
        if (isExternalDecl(decl))
            return;
        if (isImplicitSpec(decl))
            return;
        // if this enum is completely anonymous and attached to a declarator (like a VarDecl or FieldDecl), we'll get it later
        if (isTagAnonymousAndEmbedded(decl))
            return;
        if (isDeclInFunctionOrMethod(decl))
            return;

        if (!decl->isThisDeclarationADefinition()) {
            if (auto* definition = decl->getDefinition()) {
                addForwardDeclaration(definition);
            }
            // undefined and unused forward declaration if above condition fails
            return;
        }

        return serialize<EnumDeclWrapper>(decl);
    }
    catch (const DeclExceptionBase&) {
        throw;
    }
    catch (std::exception& e) {
        throw DeclException(decl, "{}", e.what());
    }
}

void UEMeta::DeclDb::serializeIfNeeded(clang::VarDecl* decl) {
    try {
        if (!decl)
            return;
        if (visited_decls.contains(decl))
            return;
        visited_decls.insert(decl);
        if (isExternalDecl(decl))
            return;
        if (isExternalDecl(decl->getTemplateInstantiationPattern()))
            return;
        if (decl->isLocalVarDeclOrParm())
            return;
        if (decl->isCXXClassMember())
            return;
        if (isImplicitSpec(decl))
            return;
        if (isDeclInFunctionOrMethod(decl))
            return;

        // An extern declaration can defer to a definition, but extern with an initializer is itself a definition.
        if (decl->isThisDeclarationADefinition() == clang::VarDecl::DeclarationOnly) {
            if (auto* definition = decl->getDefinition()) {
                addForwardDeclaration(definition);
                return;
            }
            // Preserve one declaration when the variable is defined outside this translation unit.
            if (decl_to_identity_map.contains(decl->getCanonicalDecl())) {
                return;
            }
        }

        return serialize<VarDeclWrapper>(decl);
    }
    catch (const DeclExceptionBase&) {
        throw;
    }
    catch (std::exception& e) {
        throw DeclException(decl, "{}", e.what());
    }
}

void UEMeta::DeclDb::serializeIfNeeded(clang::RecordDecl* decl) {
    try {
        if (!decl || visited_decls.contains(decl))
            return;
        visited_decls.insert(decl);
        if (decl->isImplicit() || isExternalDecl(decl) || isDeclInFunctionOrMethod(decl))
            return;
        if (isTagAnonymousAndEmbedded(decl))
            return;

        // Implicit instantiations never produce top-level metadata.
        if (const auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(decl)) {
            if (isExternalDecl(cxx->getTemplateInstantiationPattern()))
                return;
            if (isImplicitSpec(cxx))
                return;
        }

        // Semantically anonymous member storage is extracted by its nearest owning record.
        if (decl->isAnonymousStructOrUnion() && decl->getDeclContext()->getNonTransparentContext()->isRecord())
            return;

        if (!decl->isThisDeclarationADefinition()) {
            if (auto* definition = decl->getDefinition()) {
                addForwardDeclaration(definition);
            }
            // undefined and unused forward declaration if above condition fails
            return;
        }

        return serialize<RecordDeclWrapper>(decl);
    }
    catch (const DeclExceptionBase&) {
        throw;
    }
    catch (std::exception& e) {
        throw DeclException(decl, "{}", e.what());
    }
}

void UEMeta::DeclDb::serializeIfNeeded(clang::FunctionDecl* decl) {
    try {
        if (!decl)
            return;
        if (visited_decls.contains(decl))
            return;
        visited_decls.insert(decl); //todo make above a oneliner with return value
        if (isExternalDecl(decl))
            return;
        if (isExternalDecl(decl->getTemplateInstantiationPattern()))
            return;
        if (decl->isCXXClassMember())
            return;
        if (isImplicitSpec(decl))
            return;
        if (isDeclInFunctionOrMethod(decl))
            return;

        // Defer prototypes to a known definition, preserving declarations whose bodies are outside this AST.
        if (!decl->isThisDeclarationADefinition()) {
            if (auto* definition = decl->getDefinition()) {
                addForwardDeclaration(definition); // we'll serialize the def in a later visit
                return;
            }
            // Clang keeps hidden friend prototypes in dependent classes separate from the namespace declaration.
            if (decl->getFriendObjectKind() == clang::Decl::FOK_Undeclared && decl->getLexicalDeclContext()->isDependentContext())
                return;
            // no definition in this TU, but forward decls of free functions give enough info to serialize, so
            // serialize if we haven't done so already by returning here if it has a serialized identity
            if (decl_to_identity_map.contains(decl->getCanonicalDecl())) {
                return;
            }
        }

        return serialize<FunctionDeclWrapper<>>(decl);
    }
    catch (const DeclExceptionBase&) {
        throw;
    }
    catch (std::exception& e) {
        throw DeclException(decl, "{}", e.what());
    }
}

void UEMeta::DeclDb::addForwardDeclaration(clang::Decl* for_decl) {
    const auto* tag      = llvm::dyn_cast_or_null<clang::TagDecl>(for_decl);
    const auto* function = llvm::dyn_cast_or_null<clang::FunctionDecl>(for_decl);
    const auto* variable = llvm::dyn_cast_or_null<clang::VarDecl>(for_decl);
    if (!(tag && tag->isThisDeclarationADefinition()) && !(function && function->isThisDeclarationADefinition()) &&
        !(variable && variable->isThisDeclarationADefinition() == clang::VarDecl::Definition)) {
        throw DeclException(for_decl, "Failed to addForwardDeclaration because the declaration is not a record, enum, function or variable definition!");
    }
    if (isOutsideWhitelist(for_decl))
        return;
    if (const auto other_decls = decl_to_forward_decl_occurrence_map.find(for_decl); other_decls != decl_to_forward_decl_occurrence_map.end()) {
        other_decls->second.emplace_back(allocateDeclOccurrence());
    }
    else {
        decl_to_forward_decl_occurrence_map.insert({for_decl, {allocateDeclOccurrence()}});
    }
}

void UEMeta::DeclDb::addDeclarationAsVisited(clang::Decl* decl) {
    if (!decl) {
        throw DeclException(decl, "Failed to addDeclarationAsVisited because decl is null!");
    }

    visited_decls.insert(decl);
}

void UEMeta::DeclDb::awaitPendingSerializations() { return Serializer::getSerializer().awaitPendingSerializations(); }

void UEMeta::DeclDb::serializeForwardDeclarations() {
    const auto arena = std::make_shared<google::protobuf::Arena>();
    auto*      p_msg = google::protobuf::Arena::Create<ParserTypes::ForwardDeclarationList>(arena.get());
    for (auto& decl_list_pair : decl_to_forward_decl_occurrence_map) {
        if (auto hash = decl_to_identity_map.find(decl_list_pair.first->getCanonicalDecl()); hash != decl_to_identity_map.end()) {
            auto* p_list = p_msg->add_forward_declarations();
            hash->second.putProtoHash(p_list->mutable_type_id());
            for (const unsigned long long occ_index : decl_list_pair.second) {
                p_list->add_occurrence_indices(occ_index);
            }
        }
        else {
            std::string              buffer;
            llvm::raw_string_ostream os(buffer);
            decl_list_pair.first->print(os);
            UEM_WARN("Failed to find definition hash for decl {}, but it was forward declared!", buffer);
        }
    }
    p_msg->set_version(Config::getConfig().getVersion());

    if (Config::getConfig().getMode() == Config::Mode::Repl) {
        std::string out;
        Serializer::getSerializer().saveToString(p_msg, out);
        std::cout << out << std::endl;
    }

    if (!Config::getConfig().getOutputDirectory().isEmptyPath()) {
        Serializer::getSerializer().saveToFile(p_msg, arena);
    }
}

void UEMeta::DeclDb::serializeLateDeclarations(clang::Sema* sema) {
    const auto types = std::exchange(pending_types, {});
    const auto arena = std::make_shared<google::protobuf::Arena>();
    auto* p_msg = google::protobuf::Arena::Create<ParserTypes::LateDeclId>(arena.get());
    for (const auto type : types) {
        auto* p_id = p_msg->add_decl_ids();
        const auto* specialization = llvm::cast<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
        const auto* pattern = specialization->getTemplateInstantiationPattern();
        if (sema && !pattern && !specialization->isInvalidDecl()) {
            auto& diagnostics = sema->getDiagnostics();
            const auto restore_diagnostics = llvm::scope_exit(
                [&, suppressed = diagnostics.getSuppressAllDiagnostics()] { diagnostics.setSuppressAllDiagnostics(suppressed); });
            diagnostics.setSuppressAllDiagnostics(true);
            // Clang may select the source declaration before a class-body error.
            sema->isCompleteType(specialization->getLocation(), type);
            pattern = specialization->getTemplateInstantiationPattern();
        }
        if (pattern) {
            ParserTypes::TypeRef result;
            queryDeclIdentityFields(pattern->getDefinitionOrSelf(), result);
            if (result.has_decl_id())
                *p_id = result.decl_id();
        }
    }

    if (Config::getConfig().getMode() == Config::Mode::Repl) {
        std::string out;
        Serializer::getSerializer().saveToString(p_msg, out);
        std::cout << out << std::endl;
    }

    if (!Config::getConfig().getOutputDirectory().isEmptyPath())
        Serializer::getSerializer().saveToFile(p_msg, arena);
}

void UEMeta::DeclDb::reset() {
    pending_types.clear();
    deferred_template_contexts.clear();
    decl_to_identity_map.clear();
    decl_to_forward_decl_occurrence_map.clear();
    identity_to_decl_map.clear();
    visited_decls.clear();
}

bool isDeclInFunctionOrMethod(const clang::Decl* decl) {
    if (!decl)
        return false;

    auto rec_is_in_function_or_method = [](this auto self, const clang::DeclContext* decl_context) {
        if (!decl_context)
            return false;
        if (decl_context->isFunctionOrMethod())
            return true;
        return self(decl_context->getParent());
    };

    return rec_is_in_function_or_method(decl->getDeclContext());
}

bool isDeclInSystemOrStdHeader(const clang::Decl* decl) {
    if (!decl)
        return false;
    if (decl->isInStdNamespace())
        return true;

    const auto& sm  = decl->getASTContext().getSourceManager();
    const auto  loc = sm.getSpellingLoc(decl->getLocation());
    return sm.isInSystemHeader(loc) || sm.isInSystemMacro(loc);
}
