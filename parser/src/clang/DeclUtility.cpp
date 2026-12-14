#include "UEMeta/clang/DeclUtility.hpp"

#include "UEMeta/clang/Exception.hpp"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ExprConcepts.h"
#include "clang/AST/QualTypeNames.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/CharInfo.h"
#include "clang/Lex/Lexer.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"

namespace {
    uint64_t next_decl_occurrence = 0;

    bool printAnonymousNamespaceFallback(llvm::raw_ostream& os, const clang::Decl* decl,
                                         bool flatten_anonymous_namespace = false) {
        const auto* named_decl = llvm::dyn_cast<clang::NamedDecl>(decl);
        const auto* scope = llvm::dyn_cast<clang::NamespaceDecl>(decl->getDeclContext()->getRedeclContext());
        if (!named_decl || !scope || !scope->isAnonymousNamespace())
            return false;

        if (flatten_anonymous_namespace)
            os << "::";
        else
            named_decl->printNestedNameSpecifier(os, UEMeta::getPrintingPolicyForDependence(decl->getASTContext(), true));
        return true;
    }

    clang::PrintingPolicy hashPrintingPolicy(const clang::ASTContext& context, bool dependent) {
        auto policy = UEMeta::getPrintingPolicyForDependence(context, dependent);
        policy.SuppressUnwrittenScope = true;
        return policy;
    }

    void printFileScope(llvm::raw_ostream& os, const clang::DeclContext* scope, const clang::PrintingPolicy& policy) {
        // TypeName can lose or repeat the global qualifier across anonymous namespaces.
        os << "::";
        while (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(scope)) {
            if (!ns->isAnonymousNamespace()) {
                ns->printQualifiedName(os, policy);
                os << "::";
                return;
            }
            scope = ns->getParent()->getRedeclContext();
        }
    }

    void printTemplateArguments(llvm::raw_ostream& os, llvm::ArrayRef<clang::TemplateArgument> args,
                                llvm::function_ref<void(const clang::TemplateArgument&, size_t)> print) {
        os << '<';
        bool first = true;
        const auto append = [&](this auto self, const clang::TemplateArgument& arg, size_t index) -> void {
            if (arg.getKind() == clang::TemplateArgument::Pack) {
                for (const auto& element : arg.pack_elements())
                    self(element, index);
                return;
            }
            if (!std::exchange(first, false))
                os << ", ";
            print(arg, index);
        };
        for (const auto& [index, arg] : llvm::enumerate(args))
            append(arg, index);
        os << '>';
    }

    bool needsTemplateArgumentParens(const clang::Stmt* expression) {
        // Existing parentheses and ordinary call syntax already delimit their operands.
        if (!expression || llvm::isa<clang::ParenExpr>(expression))
            return false;
        if (const auto* op = llvm::dyn_cast<clang::BinaryOperator>(expression)) {
            if (op->getOpcode() == clang::BO_GT || op->getOpcode() == clang::BO_Shr || op->getOpcode() == clang::BO_Comma)
                return true;
        }
        if (const auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expression)) {
            if (op->getOperator() == clang::OO_Greater || op->getOperator() == clang::OO_GreaterGreater || op->getOperator() == clang::OO_Comma)
                return true;
        }
        else if (llvm::isa<clang::CallExpr>(expression)) {
            return false;
        }
        return llvm::any_of(expression->children(), needsTemplateArgumentParens);
    }

    clang::QualType unwrapDeclarator(clang::QualType type) {
        while (!type.isNull()) {
            clang::QualType element;
            if (type->isPointerType() || type->isReferenceType())
                element = type->getPointeeType();
            else if (const auto* array = type->getAsArrayTypeUnsafe())
                element = array->getElementType();
            if (element.isNull())
                break;
            type = element;
        }
        return type;
    }

    const clang::DeclaratorDecl* getTagDeclarator(const clang::TagDecl& tag) {
        if (tag.hasNameForLinkage() || !tag.isEmbeddedInDeclarator() || tag.isFreeStanding())
            return nullptr;

        // The first declarator in the defining declaration owns the type, even when
        // a comma declarator or a later decltype use embeds the same TagDecl again.
        for (auto* sibling = tag.getNextDeclInContext(); sibling; sibling = sibling->getNextDeclInContext()) {
            const auto* value = llvm::dyn_cast<clang::DeclaratorDecl>(sibling);
            if (!value || !llvm::isa<clang::VarDecl, clang::FieldDecl>(value) || !value->getIdentifier())
                continue;
            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(value); variable && !variable->isFileVarDecl() && !variable->isStaticDataMember())
                continue;
            const auto type = unwrapDeclarator(value->getType().getCanonicalType());
            const auto* target = type.isNull() ? nullptr : type->getAsTagDecl();
            if (target && target->getCanonicalDecl() == tag.getCanonicalDecl())
                return value;
        }
        return nullptr;
    }

    std::string getDeclaratorPath(const clang::DeclaratorDecl& value, const clang::PrintingPolicy& policy,
                                  const UEMeta::TemplateHashPrinter& hash_printer) {
        // Fields injected by anonymous storage are reached from its enclosing scope.
        auto* scope = value.getDeclContext()->getRedeclContext();
        while (const auto* record = llvm::dyn_cast<clang::RecordDecl>(scope)) {
            if (!record->isAnonymousStructOrUnion())
                break;
            scope = record->getDeclContext()->getRedeclContext();
        }
        if (scope->isFileContext()) {
            std::string expression;
            llvm::raw_string_ostream os{expression};
            printFileScope(os, scope, policy);
            os << value.getName();
            return expression;
        }

        const auto* record = llvm::dyn_cast<clang::RecordDecl>(scope);
        if (!record)
            return {};
        if (const auto* owner = getTagDeclarator(*record)) {
            const auto path = getDeclaratorPath(*owner, policy, hash_printer);
            return path.empty() ? std::string{} : path + '.' + value.getName().str();
        }
        if (!record->hasNameForLinkage())
            return {};
        if (const auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(record); cxx && cxx->isLocalClass())
            return {};
        auto name = hash_printer.getTypeHash(value.getASTContext().getCanonicalTagType(record));
        if (!name.starts_with("::") && !name.starts_with("decltype("))
            name.insert(0, "::");
        return name + "::" + value.getName().str();
    }

    // The owning path identifies the tag. The type being hashed supplies any declarator layers.
    std::string attachedTagHashName(const clang::TagDecl& tag, const clang::PrintingPolicy& policy,
                                    const UEMeta::TemplateHashPrinter& hash_printer) {
        if (const auto* declarator = getTagDeclarator(tag)) {
            const auto path = getDeclaratorPath(*declarator, policy, hash_printer);
            if (!path.empty())
                return "decltype(" + path + ')';
        }
        return {};
    }

    std::string replaceAttachedTags(const std::string& spelling, clang::QualType type, const clang::ASTContext& context,
                                    const clang::PrintingPolicy& policy, const UEMeta::TemplateHashPrinter& hash_printer) {
        if (spelling.find("(unnamed") == std::string::npos && spelling.find("(anonymous union") == std::string::npos)
            return {};

        struct TagNames : clang::RecursiveASTVisitor<TagNames> {
            const clang::ASTContext& context;
            const clang::PrintingPolicy& policy;
            const UEMeta::TemplateHashPrinter& hash_printer;
            llvm::SmallPtrSet<const clang::TagDecl*, 8> seen;
            // An ambiguous Clang spelling is never substituted for an arbitrary tag.
            std::unordered_map<std::string, std::string> replacements;

            TagNames(const clang::ASTContext& context, const clang::PrintingPolicy& policy, const UEMeta::TemplateHashPrinter& hash_printer) :
                context(context), policy(policy), hash_printer(hash_printer) {}

            std::string tagName(const clang::TagDecl& tag) {
                if (!tag.hasNameForLinkage())
                    return attachedTagHashName(tag, policy, hash_printer);
                std::string name;
                if (const auto* owner = llvm::dyn_cast<clang::TagDecl>(tag.getDeclContext()->getRedeclContext())) {
                    name = tagName(*owner);
                    if (!name.empty()) {
                        llvm::raw_string_ostream os{name};
                        os << "::";
                        if (const auto* alias = tag.getTypedefNameForAnonDecl())
                            alias->printName(os, policy);
                        else
                            tag.printName(os, policy);
                    }
                }
                const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(&tag);
                if (!specialization)
                    return name;

                // Render each type argument independently. Distinct nested types can have
                // the same Clang spelling when their enclosing records are both unnamed.
                std::string args;
                llvm::raw_string_ostream os{args};
                bool changed = false;
                printTemplateArguments(os, specialization->getTemplateArgs().asArray(), [&](const clang::TemplateArgument& argument, size_t) {
                    if (argument.getKind() == clang::TemplateArgument::Type) {
                        const auto type = argument.getAsType();
                        const auto original = clang::TypeName::getFullyQualifiedName(type, context, policy, true);
                        const auto normalized = replaceAttachedTags(original, type, context, policy, hash_printer);
                        changed |= !normalized.empty();
                        os << (normalized.empty() ? original : normalized);
                    }
                    else {
                        argument.print(policy, os, true);
                    }
                });
                if (name.empty() && changed) {
                    llvm::raw_string_ostream name_os{name};
                    specialization->getSpecializedTemplate()->printQualifiedName(name_os, policy);
                }
                return name.empty() ? name : name + args;
            }

            bool VisitTagType(const clang::TagType* type) {
                const auto* tag = type->getDecl();
                if (!seen.insert(tag).second)
                    return true;
                if (const auto* spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag)) {
                    for (const auto& arg : spec->getTemplateArgs().asArray())
                        TraverseTemplateArgument(arg);
                }
                const auto replacement = tagName(*tag);
                if (replacement.empty())
                    return true;
                const clang::QualType canonical = context.getCanonicalTagType(tag);
                for (auto name : {clang::TypeName::getFullyQualifiedName(canonical, context, policy, true), canonical.getAsString(policy)}) {
                    auto [entry, inserted] = replacements.try_emplace(std::move(name), replacement);
                    if (!inserted && entry->second != replacement)
                        entry->second.clear();
                }
                return true;
            }
        } tags(context, policy, hash_printer);
        tags.TraverseType(type.getCanonicalType());
        if (tags.replacements.empty())
            return {};

        // Match full Clang spellings for the AST tags, with more deeply qualified
        // names taking precedence. The lexer protects literals in template arguments.
        std::string normalized;
        const char* cursor = spelling.data();
        const char* end = cursor + spelling.size();
        clang::Lexer lexer(clang::SourceLocation(), context.getLangOpts(), cursor, cursor, end);
        clang::Token token;
        while (!lexer.LexFromRawLexer(token) && !token.is(clang::tok::eof)) {
            const char* token_start = lexer.getBufferLocation() - token.getLength();
            const std::pair<const std::string, std::string>* longest = nullptr;
            for (const auto& entry : tags.replacements) {
                if (entry.second.empty() || (longest && entry.first.size() <= longest->first.size()))
                    continue;
                llvm::StringRef rest{token_start, static_cast<size_t>(end - token_start)};
                if (rest.consume_front(entry.first) &&
                    (rest.empty() || (static_cast<unsigned char>(rest.front()) < 128 && !clang::isAsciiIdentifierContinue(rest.front()))))
                    longest = &entry;
            }
            if (longest) {
                normalized.append(cursor, token_start);
                normalized += longest->second;
                cursor = token_start + longest->first.size();
                lexer.seek(static_cast<unsigned>(cursor - spelling.data()), /*IsAtStartOfLine=*/false);
            }
        }
        if (!normalized.empty())
            normalized.append(cursor, end);
        return normalized;
    }

    std::string qualifiedTypeHash(clang::QualType type, const clang::ASTContext& context, const clang::PrintingPolicy& policy,
                                  const UEMeta::TemplateHashPrinter& hash_printer) {
        auto spelling = clang::TypeName::getFullyQualifiedName(type, context, policy, true);
        if (auto normalized = replaceAttachedTags(spelling, type, context, policy, hash_printer); !normalized.empty())
            return normalized;
        return spelling;
    }
}

uint64_t UEMeta::allocateDeclOccurrence() {
    return next_decl_occurrence++;
}

void UEMeta::resetDeclOccurrences() {
    next_decl_occurrence = 0;
}

void UEMeta::putContextFQN(llvm::raw_string_ostream& out_stream, const clang::Decl* for_decl,
                           bool flatten_anonymous_namespace) {
    if (!for_decl || !for_decl->getDeclContext()) {
        throw DeclException(for_decl, "DeclContext not found!");
    }
    clang::ASTContext& context = for_decl->getASTContext();
    // Clang resolves the supplied declaration's context itself. Passing
    // that context would skip a scope (or the translation unit entirely).
    const clang::NestedNameSpecifier scope_nns = clang::TypeName::getFullyQualifiedDeclaredContext(context, for_decl, true);
    if (!scope_nns) {
        // TypeName skips anonymous namespaces and can return an empty qualifier at file scope.
        if (!printAnonymousNamespaceFallback(out_stream, for_decl, flatten_anonymous_namespace))
            throw DeclException(for_decl, "Failed to get scope!");
        return;
    }
    // Print TypeName's rewritten qualifiers instead of recomputing declaration scopes.
    scope_nns.print(out_stream, getPrintingPolicyForDependence(context, true));
}

clang::PrintingPolicy UEMeta::getPrintingPolicyForDependence(const clang::ASTContext& context, bool is_dependent) {
    auto policy = context.getPrintingPolicy();
    // Dependent references in types AND expressions can recurse through their
    // owning specialization: N -> Box<T[N]>::N -> Box<T[N]>::... . TypeName
    // still supplies type scopes; concrete printing and hash fragments are unchanged.
    if (is_dependent)
        policy.FullyQualifiedName = false;
    return policy;
}

UEMeta::TemplateHashPrinter::TemplateHashPrinter(const clang::Decl* decl, TemplateContext enclosing) :
    decl(decl), template_context(std::move(enclosing)) {
    if (decl)
        registerTemplateParameters(decl->getDescribedTemplateParams());
}

std::string UEMeta::TemplateHashPrinter::getTypeHash(clang::QualType type) const {
    std::string out;
    llvm::raw_string_ostream os{out};
    printType(os, type.getCanonicalType());
    return out;
}

void UEMeta::TemplateHashPrinter::printContext(llvm::raw_ostream& os, const clang::Decl* named_decl) const {
    const auto* scope = named_decl->getDeclContext()->getRedeclContext();
    if (scope->isFileContext()) {
        printFileScope(os, scope, hashPrintingPolicy(getASTContext(), true));
        return;
    }
    if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(scope)) {
        if (const auto attached = attachedTagHashName(*record, hashPrintingPolicy(getASTContext(), true), *this); !attached.empty()) {
            os << attached << "::";
            return;
        }
        const clang::QualType type = getASTContext().getCanonicalTagType(record);
        if (record->hasNameForLinkage() && !type->isInstantiationDependentType()) {
            const auto name = getTypeHash(type);
            if (!name.starts_with("::") && !name.starts_with("decltype("))
                os << "::";
            os << name << "::";
            return;
        }
    }
    if (const auto qualifier = clang::TypeName::getFullyQualifiedDeclaredContext(getASTContext(), named_decl, true))
        printQualifier(os, qualifier);
}

void UEMeta::TemplateHashPrinter::withParameterScope(const clang::TemplateParameterList* params, llvm::function_ref<void()> visit) const {
    if (params->empty()) {
        visit();
        return;
    }
    const auto depth = params->getDepth();
    auto& lists = template_context.parameter_lists;
    const auto* saved_list = lists.lookup(depth);
    const auto saved_ordinal = template_context.next_ordinal;
    const llvm::scope_exit restore_scope([&] {
        if (saved_list)
            lists[depth] = saved_list;
        else
            lists.erase(depth);
        template_context.next_ordinal = saved_ordinal;
    });
    registerTemplateParameters(params);
    visit();
}

void UEMeta::TemplateHashPrinter::registerTemplateParameters(const clang::TemplateParameterList* params) const {
    if (!params || params->empty())
        return;
    template_context.parameter_lists[params->getDepth()] = params;
    auto& ordinal = template_context.next_ordinal;
    auto& spellings = *template_context.spellings;
    for (const auto* param : *params) {
        if (!spellings.contains(param))
            spellings.emplace(param, "@" + std::to_string(ordinal));
        ++ordinal;
    }
}

std::string_view UEMeta::TemplateHashPrinter::templateSpelling(const clang::Decl* param) const {
    const auto& spellings = template_context.getSpellings();
    const auto found = spellings.find(param);
    return found != spellings.end() ? std::string_view{found->second} : std::string_view{};
}

/// Canonical Clang nodes can carry only depth and index. Resolve those through the active list.
bool UEMeta::TemplateHashPrinter::printTemplateParameter(llvm::raw_ostream& os, const clang::Decl* param, unsigned depth, unsigned index) const {
    auto spelling = templateSpelling(param);
    if (spelling.empty()) {
        if (const auto* params = template_context.parameter_lists.lookup(depth); params && index < params->size())
            spelling = templateSpelling(params->getParam(index));
    }
    if (spelling.empty())
        return false;
    os << spelling;
    return true;
}

/// Recurse into type scopes such as `Owner<T>::` so the qualifier also uses the hash spelling.
void UEMeta::TemplateHashPrinter::printQualifier(llvm::raw_ostream& os, clang::NestedNameSpecifier qualifier) const {
    if (!qualifier)
        return;
    if (qualifier.getKind() == clang::NestedNameSpecifier::Kind::Type && qualifier.isDependent()) {
        printType(os, clang::QualType(qualifier.getAsType(), 0));
        os << "::";
    }
    else {
        qualifier.print(os, hashPrintingPolicy(getASTContext(), true));
    }
}

/// Give template template parameters their ordinal and other templates their qualified name.
void UEMeta::TemplateHashPrinter::printTemplateName(llvm::raw_ostream& os, clang::TemplateName name) const {
    const auto* named_template = name.getAsTemplateDecl();
    auto policy = hashPrintingPolicy(getASTContext(), true);
    if (const auto* parameter = llvm::dyn_cast_or_null<clang::TemplateTemplateParmDecl>(named_template)) {
        if (printTemplateParameter(os, parameter, parameter->getDepth(), parameter->getIndex()))
            return;
    }
    else if (named_template) {
        printContext(os, named_template);
        named_template->printName(os, policy);
        return;
    }
    if (const auto* dependent = name.getAsDependentTemplateName()) {
        printQualifier(os, dependent->getQualifier());
        if (const auto* identifier = dependent->getName().getIdentifier())
            os << identifier->getName();
        else
            os << "operator " << clang::getOperatorSpelling(dependent->getName().getOperator());
        return;
    }
    policy.PrintAsCanonical = true;
    name.print(os, policy);
}

void UEMeta::TemplateHashPrinter::printArgument(llvm::raw_ostream& os, const clang::TemplateArgument& argument) const {
    switch (argument.getKind()) {
        case clang::TemplateArgument::Type:
            printType(os, argument.getAsType().getCanonicalType());
            return;
        case clang::TemplateArgument::Template:
        case clang::TemplateArgument::TemplateExpansion:
            printTemplateName(os, argument.getAsTemplateOrTemplatePattern());
            if (argument.isPackExpansion())
                os << "...";
            return;
        case clang::TemplateArgument::Expression:
            printExpression(os, argument.getAsExpr());
            return;
        case clang::TemplateArgument::Pack:
            printArguments(os, argument.pack_elements());
            return;
        default:
            break;
    }
    argument.print(hashPrintingPolicy(getASTContext(), argument.isInstantiationDependent()), os, true);
}

/// Flatten argument packs so commas delimit the individual arguments in the hash.
void UEMeta::TemplateHashPrinter::printArguments(llvm::raw_ostream& os, llvm::ArrayRef<clang::TemplateArgument> args,
                                                const clang::TemplateParameterList* params) const {
    printTemplateArguments(os, args, [&](const clang::TemplateArgument& arg, size_t index) {
        // An expansion can shift the parameter that a subsequent argument binds to.
        if (arg.isPackExpansion())
            params = nullptr;
        if (params && index < params->size() && arg.getKind() == clang::TemplateArgument::Expression) {
            const auto* param = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(params->getParam(static_cast<unsigned>(index)));
            // A fixed parameter type makes outer grouping redundant. A placeholder
            // such as decltype(auto) can instead deduce a different type from it.
            if (param && !param->getType()->getContainedDeducedType()) {
                const auto* expression = arg.getAsExpr()->IgnoreParenImpCasts();
                while (const auto* substitution = llvm::dyn_cast<clang::SubstNonTypeTemplateParmExpr>(expression))
                    expression = substitution->getReplacement()->IgnoreParenImpCasts();
                // Keep one pair when an operator could look like an argument boundary.
                const bool grouped = needsTemplateArgumentParens(expression);
                if (grouped)
                    os << '(';
                printExpression(os, expression);
                if (grouped)
                    os << ')';
                return;
            }
        }
        printArgument(os, arg);
    });
}

void UEMeta::TemplateHashPrinter::printConcept(llvm::raw_ostream& os, const clang::ConceptReference& concept_ref) const {
    // Clang supplies the implicit constrained type separately from the written arguments.
    if (const auto* concept_decl = concept_ref.getNamedConcept()) {
        printContext(os, concept_decl);
        concept_decl->printName(os, hashPrintingPolicy(getASTContext(), true));
    }
    else {
        printQualifier(os, concept_ref.getNestedNameSpecifierLoc().getNestedNameSpecifier());
        os << concept_ref.getConceptNameInfo().getName().getAsString();
    }
    if (const auto* args = concept_ref.getTemplateArgsAsWritten(); args && args->getLAngleLoc().isValid()) {
        os << '<';
        llvm::interleave(args->arguments(), os, [&](const auto& arg) { printArgument(os, arg.getArgument()); }, ", ");
        os << '>';
    }
}

void UEMeta::TemplateHashPrinter::printRequiresExpression(llvm::raw_ostream& os, const clang::RequiresExpr& expression) const {
    const auto parameter_count = requires_parameters.size();
    const llvm::scope_exit restore_scope([&] { requires_parameters.resize(parameter_count); });
    os << "requires(";
    llvm::interleave(expression.getLocalParameters(), os, [&](const clang::ParmVarDecl* param) {
        printType(os, getASTContext().getCanonicalParamType(param->getType()));
        os << " @req" << requires_parameters.size();
        requires_parameters.push_back(param);
    }, ", ");
    os << "){";
    for (const auto* requirement : expression.getRequirements()) {
        if (const auto* type = llvm::dyn_cast<clang::concepts::TypeRequirement>(requirement)) {
            os << "typename ";
            if (!type->isSubstitutionFailure())
                printType(os, type->getType()->getType().getCanonicalType());
        }
        else if (const auto* nested = llvm::dyn_cast<clang::concepts::NestedRequirement>(requirement)) {
            os << "requires ";
            if (!nested->hasInvalidConstraint())
                printExpression(os, nested->getConstraintExpr());
        }
        else if (const auto* check = llvm::dyn_cast<clang::concepts::ExprRequirement>(requirement)) {
            if (check->isCompound())
                os << '{';
            if (!check->isExprSubstitutionFailure())
                printExpression(os, check->getExpr());
            if (check->isCompound())
                os << '}';
            if (check->hasNoexceptRequirement())
                os << " noexcept";
            if (const auto& result = check->getReturnTypeRequirement(); result.isTypeConstraint()) {
                os << " -> ";
                printConcept(os, *result.getTypeConstraint()->getConceptReference());
            }
        }
        os << ';';
    }
    os << '}';
}

void UEMeta::TemplateHashPrinter::printExpression(llvm::raw_ostream& os, const clang::Expr* expression) const {
    printExpression(os, expression, /*canonical_decltype=*/false);
}

void UEMeta::TemplateHashPrinter::printExpression(llvm::raw_ostream& os, const clang::Expr* expression, bool canonical_decltype) const {
    // Let Clang handle expression syntax while template references are resolved from AST nodes.
    struct Printer : clang::PrinterHelper {
        const TemplateHashPrinter& hash_printer;
        bool canonical_decltype;
        Printer(const TemplateHashPrinter& hash_printer, bool canonical_decltype) : hash_printer(hash_printer), canonical_decltype(canonical_decltype) {}

        std::string parameterSpelling(const clang::NamedDecl* declaration) const {
            const auto* param = llvm::dyn_cast<clang::ParmVarDecl>(declaration);
            if (!param)
                return {};
            const auto& local_parameters = hash_printer.requires_parameters;
            if (const auto found = llvm::find(local_parameters, param); found != local_parameters.end())
                return "@req" + std::to_string(found - local_parameters.begin());
            const auto* owner = llvm::dyn_cast<clang::FunctionDecl>(param->getDeclContext());
            if (owner && (canonical_decltype || owner->getCanonicalDecl() == hash_printer.decl->getCanonicalDecl())) {
                // Canonical decltype can reuse an expression from another function.
                // Clang identifies its parameters by prototype depth and position.
                if (const auto depth = param->getFunctionScopeDepth(); depth != 0)
                    return "@arg" + std::to_string(depth) + '.' + std::to_string(param->getFunctionScopeIndex());
                return "@arg" + std::to_string(param->getFunctionScopeIndex());
            }
            return {};
        }

        bool handledStmt(clang::Stmt* stmt, llvm::raw_ostream& os) override {
            if (const auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(stmt)) {
                if (const auto* param = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(ref->getDecl())) {
                    return hash_printer.printTemplateParameter(os, param, param->getDepth(), param->getIndex());
                }
                if (const auto spelling = parameterSpelling(ref->getDecl()); !spelling.empty()) {
                    os << spelling;
                    return true;
                }
            }
            else if (const auto* pack = llvm::dyn_cast<clang::SizeOfPackExpr>(stmt)) {
                if (const auto spelling = hash_printer.templateSpelling(pack->getPack()); !spelling.empty()) {
                    os << "sizeof...(" << spelling << ')';
                    return true;
                }
                if (const auto spelling = parameterSpelling(pack->getPack()); !spelling.empty()) {
                    os << "sizeof...(" << spelling << ')';
                    return true;
                }
            }
            else if (const auto* constraint = llvm::dyn_cast<clang::ConceptSpecializationExpr>(stmt)) {
                hash_printer.printConcept(os, *constraint->getConceptReference());
                return true;
            }
            else if (const auto* requirement = llvm::dyn_cast<clang::RequiresExpr>(stmt)) {
                hash_printer.printRequiresExpression(os, *requirement);
                return true;
            }
            else if (const auto* trait = llvm::dyn_cast<clang::UnaryExprOrTypeTraitExpr>(stmt); trait && trait->isArgumentType()) {
                os << clang::getTraitSpelling(trait->getKind()) << '(';
                hash_printer.printType(os, trait->getArgumentType().getCanonicalType());
                os << ')';
                return true;
            }
            return false;
        }
    } printer(*this, canonical_decltype);
    auto policy = hashPrintingPolicy(getASTContext(), expression->isInstantiationDependent());
    policy.PrintAsCanonical = hasTemplateParameters();
    expression->printPretty(os, &printer, policy);
}

/// Render dependent type structure and substitute parameters as their AST nodes are visited.
void UEMeta::TemplateHashPrinter::printType(llvm::raw_ostream& os, clang::QualType type) const {
    const bool dependent = type->isInstantiationDependentType();
    auto& context = getASTContext();
    auto policy = hashPrintingPolicy(context, dependent);
    if (const auto* tag = type->getAsTagDecl(); tag && !tag->hasNameForLinkage()) {
        if (const auto attached = attachedTagHashName(*tag, policy, *this); !attached.empty()) {
            const auto qualifiers = type.getQualifiers().getAsString(policy);
            if (!qualifiers.empty())
                os << qualifiers << ' ';
            os << attached;
            return;
        }
    }
    if (!dependent && context.getLangOpts().CPlusPlus) {
        // Clang's fully qualified printer preserves named scopes after suppressing anonymous ones.
        // TypeName also canonicalizes specialization arguments that TagType prints as written.
        policy.FullyQualifiedName = true;
        os << qualifiedTypeHash(type, context, policy, *this);
        return;
    }
    if (!hasTemplateParameters()) {
        os << qualifiedTypeHash(type, context, policy, *this);
        return;
    }

    const auto unqualified = type.getUnqualifiedType();
    const auto quals = type.getQualifiers().getAsString(policy);
    // Pointer qualifiers follow the pointer. Other qualifiers precede the type they describe.
    if (const auto* pointer = unqualified->getAs<clang::PointerType>()) {
        printType(os, pointer->getPointeeType());
        os << " *";
        if (!quals.empty())
            os << ' ' << quals;
        return;
    }
    if (const auto* ref = unqualified->getAs<clang::ReferenceType>()) {
        printType(os, ref->getPointeeType());
        os << (llvm::isa<clang::LValueReferenceType>(ref) ? " &" : " &&");
        return;
    }
    if (const auto* array = context.getAsArrayType(type)) {
        // Clang applies array qualifiers to the element type, where the printer can place them correctly.
        auto element = array->getElementType();
        while (const auto* inner = context.getAsArrayType(element))
            element = inner->getElementType();
        printType(os, element);
        for (auto* dimension = array; dimension; dimension = context.getAsArrayType(dimension->getElementType())) {
            os << '[';
            if (const auto* sized = llvm::dyn_cast<clang::DependentSizedArrayType>(dimension)) {
                if (const auto* bound = sized->getSizeExpr())
                    printExpression(os, bound);
            }
            else if (const auto* constant = llvm::dyn_cast<clang::ConstantArrayType>(dimension)) {
                os << constant->getSize();
            }
            else if (const auto* variable = llvm::dyn_cast<clang::VariableArrayType>(dimension); variable && variable->getSizeExpr()) {
                printExpression(os, variable->getSizeExpr());
            }
            os << ']';
        }
        return;
    }
    if (!quals.empty())
        os << quals << ' ';
    if (const auto* param = unqualified->getAs<clang::TemplateTypeParmType>()) {
        if (!printTemplateParameter(os, param->getDecl(), param->getDepth(), param->getIndex()))
            os << unqualified.getAsString(policy);
    }
    else if (const auto* tag = unqualified->getAsTagDecl()) {
        printContext(os, tag);
        if (const auto* alias = tag->getTypedefNameForAnonDecl())
            alias->printName(os, policy);
        else
            tag->printName(os, policy);
        if (const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag))
            printArguments(os, specialization->getTemplateArgs().asArray(), specialization->getSpecializedTemplate()->getTemplateParameters());
        else if (const auto* primary = tag->getDescribedTemplate())
            printArguments(os, primary->getTemplateParameters()->getInjectedTemplateArgs(context), primary->getTemplateParameters());
    }
    else if (const auto* specialization = unqualified->getAs<clang::TemplateSpecializationType>()) {
        printTemplateName(os, specialization->getTemplateName());
        const auto* templated = specialization->getTemplateName().getAsTemplateDecl();
        printArguments(os, specialization->template_arguments(), templated ? templated->getTemplateParameters() : nullptr);
    }
    else if (const auto* pack = unqualified->getAs<clang::PackExpansionType>()) {
        printType(os, pack->getPattern());
        os << "...";
    }
    else if (const auto* dependent_name = unqualified->getAs<clang::DependentNameType>()) {
        printQualifier(os, dependent_name->getQualifier());
        os << dependent_name->getIdentifier()->getName();
    }
    else if (const auto* decltype_type = unqualified->getAs<clang::DecltypeType>()) {
        os << "decltype(";
        printExpression(os, decltype_type->getUnderlyingExpr(), /*canonical_decltype=*/true);
        os << ')';
    }
    else {
        policy.PrintAsCanonical = true;
        os << unqualified.getAsString(policy);
    }
}


UEMeta::Hash::Hash(boost::hash2::xxh3_128& hasher) {
    boost::hash2::digest<16> result = hasher.result();
    const auto*              values = reinterpret_cast<uint64_t*>(result.data());
    a                               = values[0];
    b                               = values[1];
}

UEMeta::Hash::Hash(const ParserTypes::Hash& hash) {
    a = hash.a();
    b = hash.b();
}

void UEMeta::Hash::putProtoHash(ParserTypes::Hash* hash) const {
    hash->set_a(a);
    hash->set_b(b);
}
