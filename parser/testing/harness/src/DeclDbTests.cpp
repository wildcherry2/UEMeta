#include <fstream>
#include <iterator>
#include <stdexcept>
#include <type_traits>

#include "CallableTest.hpp"
#include "UEMeta/clang/Exception.hpp"
#include "UEMeta/clang/DeclUtility.hpp"
#include "WrapperTest.hpp"
#include "clang/AST/DeclTemplate.h"
#include "clang/Lex/Preprocessor.h"
#include "google/protobuf/util/json_util.h"

namespace {
    using namespace UEMeta::Testing;
    using UEMeta::Config;
    using UEMeta::DeclDb;
    using UEMeta::Hash;
    using Format = Config::SerializationFormat;

    // Restore the process's normal binary configuration after each forward-file test.
    class ScopedSerializationFormat {
    public:
        explicit ScopedSerializationFormat(Config::SerializationFormat format) : previous(Config::getConfig().getFormat()) {
            Config::getConfig().setFormatForTesting(format);
        }
        ~ScopedSerializationFormat() { Config::getConfig().setFormatForTesting(previous); }
        ScopedSerializationFormat(const ScopedSerializationFormat&)            = delete;
        ScopedSerializationFormat& operator=(const ScopedSerializationFormat&) = delete;

    private:
        Config::SerializationFormat previous;
    };

    Hash identity(uint64_t a, uint64_t b) {
        Hash result{};
        result.a = a;
        result.b = b;
        return result;
    }

    template <typename T>
    std::vector<T*> declarations(clang::DeclContext* context, llvm::StringRef name = {}) {
        std::vector<T*> result;
        for (auto* declaration : context->decls()) {
            if (auto* candidate = llvm::dyn_cast<T>(declaration);
                candidate && !candidate->isImplicit() && (name.empty() || candidate->getName() == name))
                result.push_back(candidate);
        }
        return result;
    }

    ParserTypes::TypeRef queryDeclRef(const clang::Decl* decl) {
        ParserTypes::TypeRef ref;
        DeclDb::queryDeclIdentity(decl, ref);
        return ref;
    }

    ParserTypes::TypeRef queryTypeRef(const clang::ASTContext& context, clang::QualType type, clang::QualType* unwrapped = nullptr) {
        ParserTypes::TypeRef ref;
        DeclDb::queryType(type, context, ref, unwrapped);
        return ref;
    }

    void expectQuery(const ParserTypes::TypeRef& actual, const Hash& expected) {
        ASSERT_TRUE(actual.has_decl_id());
        expectId(actual.decl_id(), expected);
    }

    void expectQuery(const ParserTypes::TypeRef& actual, uint64_t expected) {
        ASSERT_TRUE(actual.has_forward_decl_index());
        EXPECT_EQ(actual.forward_decl_index(), expected);
    }

    void expectQuery(const ParserTypes::TypeRef& actual, bool builtin) {
        if (builtin)
            EXPECT_TRUE(actual.is_builtin_or_template());
        else
            EXPECT_TRUE(actual.is_unknown());
    }

    void expectQuery(const ParserTypes::TypeRef& actual, llvm::StringRef header) {
        ASSERT_TRUE(actual.has_header());
        EXPECT_EQ(actual.header(), header.str());
    }

    class DeclDbTest : public WrapperTest {
    protected:
        static std::filesystem::path forwardPath() {
            return Config::getConfig().getOutputDirectory().getUnderlyingPath() /
                   (Config::getConfig().getFormat() == Format::Json ? "fwd.json" : "fwd.bin");
        }

        static ParserTypes::ForwardDeclarationList readForwardFile() {
            ParserTypes::ForwardDeclarationList result;
            std::ifstream                       input{forwardPath(), std::ios::binary};
            EXPECT_TRUE(input.is_open()) << forwardPath();
            if (Config::getConfig().getFormat() == Format::Json) {
                const std::string json{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
                const auto        status = google::protobuf::util::JsonStringToMessage(json, &result);
                EXPECT_TRUE(status.ok()) << status.ToString();
            }
            else {
                EXPECT_TRUE(result.ParseFromIstream(&input));
            }
            return result;
        }

        static ParserTypes::LateDeclId readLateFile() {
            const bool json = Config::getConfig().getFormat() == Format::Json;
            const auto path = Config::getConfig().getOutputDirectory().getUnderlyingPath() /
                              (json ? "late_decls.json" : "late_decls.bin");
            std::ifstream input{path, std::ios::binary};
            EXPECT_TRUE(input.is_open()) << path;
            ParserTypes::LateDeclId result;
            if (json) {
                const std::string contents{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
                const auto status = google::protobuf::util::JsonStringToMessage(contents, &result);
                EXPECT_TRUE(status.ok()) << status.ToString();
            }
            else {
                EXPECT_TRUE(result.ParseFromIstream(&input));
            }
            return result;
        }

        static void expectLateIndex(const ParserTypes::TypeRef& query, uint64_t index) {
            ASSERT_TRUE(query.has_late_decl_index());
            EXPECT_EQ(query.late_decl_index(), index);
        }

        static ParserTypes::ForwardDeclarationList forwardList(std::string_view declarations = {}) {
            auto expected = proto<ParserTypes::ForwardDeclarationList>(declarations);
            expected.set_version("test-version");
            return expected;
        }

        // DenseMap iteration order is unspecified; order within each occurrence
        // list is part of the file contract and must remain significant.
        static void expectForwards(const ParserTypes::ForwardDeclarationList& actual, const ParserTypes::ForwardDeclarationList& expected) {
            google::protobuf::util::MessageDifferencer differencer;
            differencer.TreatAsSet(actual.GetDescriptor()->FindFieldByName("forward_declarations"));
            std::string differences;
            differencer.ReportDifferencesToString(&differences);
            EXPECT_TRUE(differencer.Compare(expected, actual)) << differences;
        }
    };

    TEST_F(DeclDbTest, NullInputsAndUnknownIdentitiesDoNotCreateState) {
        expectQuery(queryDeclRef(nullptr), false);
        EXPECT_EQ(DeclDb::queryDecl(Hash{}), nullptr);
        EXPECT_EQ(DeclDb::queryDecl(identity(1, 2)), nullptr);
        EXPECT_THROW(DeclDb::addDeclIdentity(nullptr, identity(1, 2)), UEMeta::DeclException<>);
        EXPECT_THROW(DeclDb::addDeclarationAsVisited(nullptr), UEMeta::DeclException<>);
        DeclDb::serializeIfNeeded(static_cast<clang::RecordDecl*>(nullptr));
        DeclDb::serializeIfNeeded(static_cast<clang::EnumDecl*>(nullptr));
        DeclDb::serializeIfNeeded(static_cast<clang::FunctionDecl*>(nullptr));
        DeclDb::serializeIfNeeded(static_cast<clang::VarDecl*>(nullptr));
        auto* context = parseCode("struct Unknown {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        expectQuery(queryDeclRef(records[0]), false);
        clang::QualType unwrapped = context->IntTy;
        expectQuery(queryTypeRef(*context, {}, &unwrapped), false);
        EXPECT_TRUE(unwrapped.isNull());
        EXPECT_TRUE(outputFiles().empty());
    }

    TEST_F(DeclDbTest, QueriesReplaceOnlyTheIdentityOfAnArenaAllocatedTypeRef) {
        auto* context = parseCode("struct Known {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        const auto id = identity(17, 29);
        DeclDb::addDeclIdentity(records[0], id);

        auto& ref = *google::protobuf::Arena::Create<ParserTypes::TypeRef>(arena.get());
        *ref.mutable_type_name() = versioned<ParserTypes::VersionedString>("Known");
        ref.set_header("previous.hpp");
        ASSERT_TRUE(DeclDb::queryType(context->getCanonicalTagType(records[0]), *context, ref));
        expectQuery(ref, id);
        EXPECT_EQ(ref.decl_id().GetArena(), arena.get());

        ASSERT_TRUE(DeclDb::queryType(context->IntTy, *context, ref));
        expectQuery(ref, true);
        DeclDb::queryDeclIdentity(nullptr, ref);
        expectQuery(ref, false);
        expectVersioned(ref.type_name(), "Known");
    }

    TEST_F(DeclDbTest, VersionedQueriesKeepSourceSpellingAndReplaceIdentityOnReuse) {
        auto* context = parseCode("struct Known {}; using Alias = Known; extern const Alias* value;");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        ASSERT_EQ(variables.size(), 1u);
        const auto id = identity(17, 29);
        DeclDb::addDeclIdentity(records[0], id);

        const auto type = variables[0]->getType();
        ParserTypes::TypeRef plain;
        clang::QualType unwrapped;
        ASSERT_TRUE(DeclDb::queryType(type, *context, plain, &unwrapped));
        expectQuery(plain, id);
        expectVersioned(plain.type_name(), "const ::Alias *");
        EXPECT_TRUE(context->hasSameType(unwrapped, context->getCanonicalTagType(records[0]).withConst()));

        auto& ref = *google::protobuf::Arena::Create<ParserTypes::VersionedTypeRef>(arena.get());
        *ref.mutable_late_decl_index() = versioned<ParserTypes::VersionedUint64>(0);
        ASSERT_TRUE(DeclDb::queryType(type, *context, ref));
        expectProto(ref, versionedRef(plain));
        EXPECT_EQ(ref.decl_id().GetArena(), arena.get());

        ref.clear_type_name();
        ASSERT_TRUE(DeclDb::queryDeclIdentity(records[0], ref));
        expectId(ref.decl_id(), id);
        expectVersioned(ref.type_name(), "::Known");
        ASSERT_TRUE(DeclDb::queryDeclIdentity(nullptr, ref));
        EXPECT_FALSE(ref.has_decl_id());
        expectProto(ref.is_unknown(), boolean(true));
        expectVersioned(ref.type_name(), "::Known");
    }

    TEST_F(DeclDbTest, RegisteredIdentitySupportsReverseLookupAndPreventsSerialization) {
        auto* context = parseCode("struct Known {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        const auto id = identity(17, 29);
        DeclDb::addDeclIdentity(records[0], id);
        DeclDb::addDeclIdentity(records[0], id);
        expectQuery(queryDeclRef(records[0]), id);
        EXPECT_EQ(DeclDb::queryDecl(id), records[0]);
        DeclDb::serializeIfNeeded(records[0]);
        EXPECT_TRUE(outputFiles().empty());
    }

    TEST_F(DeclDbTest, RejectsChangesToRegisteredIdentities) {
        auto* context = parseCode("struct First {}; struct Second {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 2u);
        const auto first_id  = identity(17, 29);
        const auto second_id = identity(31, 37);
        const auto unused_id = identity(41, 43);
        DeclDb::addDeclIdentity(records[0], first_id);
        DeclDb::addDeclIdentity(records[1], second_id);

        EXPECT_THROW(DeclDb::addDeclIdentity(records[0], unused_id), UEMeta::DeclException<>);
        EXPECT_THROW(DeclDb::addDeclIdentity(records[0], second_id), UEMeta::DeclException<>);
        expectQuery(queryDeclRef(records[0]), first_id);
        expectQuery(queryDeclRef(records[1]), second_id);
        EXPECT_EQ(DeclDb::queryDecl(first_id), records[0]);
        EXPECT_EQ(DeclDb::queryDecl(second_id), records[1]);
        EXPECT_EQ(DeclDb::queryDecl(unused_id), nullptr);
    }

    TEST_F(DeclDbTest, RedeclarationsShareIdentityAndRejectHashChangesWithoutChangingState) {
        auto* context = parseCode("extern int value; extern int value;");
        ASSERT_NE(context, nullptr);
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(variables.size(), 2u);
        const auto id = identity(17, 29);
        const auto changed_id = identity(31, 37);
        // Register a noncanonical node first; reverse lookup retains that actual node.
        DeclDb::addDeclIdentity(variables[1], id);
        expectQuery(queryDeclRef(variables[0]), id);
        EXPECT_THROW(DeclDb::addDeclIdentity(variables[0], changed_id), UEMeta::DeclException<>);
        EXPECT_NO_THROW(DeclDb::addDeclIdentity(variables[0], id));
        for (const auto* variable : variables)
            expectQuery(queryDeclRef(variable), id);
        EXPECT_EQ(DeclDb::queryDecl(id), variables[1]);
        EXPECT_EQ(DeclDb::queryDecl(changed_id), nullptr);
        // Both successfully registered occurrences are visited, even when sharing an identity.
        for (auto* variable : variables)
            DeclDb::serializeIfNeeded(variable);
        EXPECT_TRUE(outputFiles().empty());
    }

    TEST_F(DeclDbTest, RepeatedFunctionPrototypesSerializeWithoutIdentityCollisions) {
        auto* context = parseCode(R"cpp(
            void ordinary(int);
            void ordinary(int);
            template<typename A, typename B> void fn(A a, B b);
            template<typename A, typename B> void fn(A a, B b);
        )cpp");
        ASSERT_NE(context, nullptr);
        auto functions = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl());
        for (auto* function_template : declarations<clang::FunctionTemplateDecl>(context->getTranslationUnitDecl()))
            functions.push_back(function_template->getTemplatedDecl());
        ASSERT_EQ(functions.size(), 4u);
        for (auto* function : functions)
            ASSERT_NO_THROW(DeclDb::serializeIfNeeded(function));
        const auto ordinary_id = functionId("::ordinary", "(int)");
        const auto template_id = functionId("::fn", "(@0,@1)<typename,typename><> -> void");
        for (std::size_t i = 0; i < functions.size(); ++i)
            expectQuery(queryDeclRef(functions[i]), i < 2 ? ordinary_id : template_id);
        EXPECT_EQ(DeclDb::queryDecl(ordinary_id), functions[0]);
        EXPECT_EQ(DeclDb::queryDecl(template_id), functions[2]);
        EXPECT_EQ(outputFiles().size(), 2u);
    }

    TEST_F(DeclDbTest, RejectsIdentityHashCollisionsWithoutChangingState) {
        auto* context = parseCode("struct First {}; struct Second {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 2u);
        const auto id = identity(17, 29);
        DeclDb::addDeclIdentity(records[0], id);

        EXPECT_THROW(DeclDb::addDeclIdentity(records[1], id), UEMeta::DeclException<>);
        EXPECT_EQ(DeclDb::queryDecl(id), records[0]);
        expectQuery(queryDeclRef(records[0]), id);
        expectQuery(queryDeclRef(records[1]), false);

        // The rejected declaration must remain eligible for serialization.
        DeclDb::serializeIfNeeded(records[1]);
        EXPECT_TRUE(queryDeclRef(records[1]).has_decl_id());
        EXPECT_EQ(outputFiles().size(), 1u);
    }

    TEST_F(DeclDbTest, RejectsForwardOccurrencesForNullNonDefinitionsAndOtherDeclarationKinds) {
        auto* context = parseCode("struct Record; enum class Enum; void function(); extern int variable; namespace N {}");
        ASSERT_NE(context, nullptr);
        EXPECT_THROW(DeclDb::addForwardDeclaration(nullptr), UEMeta::DeclException<>);
        unsigned checked = 0;
        for (auto* declaration : context->getTranslationUnitDecl()->decls()) {
            if (declaration->isImplicit())
                continue;
            EXPECT_THROW(DeclDb::addForwardDeclaration(declaration), UEMeta::DeclException<>);
            ++checked;
        }
        EXPECT_EQ(checked, 5u);
        // Rejections must not consume occurrence indices.
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 0u);
    }

    TEST_F(DeclDbTest, LatestForwardOccurrenceYieldsToDefinitionIdentity) {
        auto* context = parseCode("struct Record {}; enum class Enum {}; void function(); void function() {}");
        ASSERT_NE(context, nullptr);
        const auto records   = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto enums     = declarations<clang::EnumDecl>(context->getTranslationUnitDecl());
        const auto functions = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        ASSERT_EQ(enums.size(), 1u);
        ASSERT_EQ(functions.size(), 2u);
        const std::vector<clang::Decl*> definitions{records[0], enums[0], functions[1]};
        for (std::size_t i = 0; i < definitions.size(); ++i) {
            DeclDb::addForwardDeclaration(definitions[i]);
            expectQuery(queryDeclRef(definitions[i]), uint64_t{2 * i});
            DeclDb::addForwardDeclaration(definitions[i]);
            expectQuery(queryDeclRef(definitions[i]), uint64_t{2 * i + 1});
        }
        expectQuery(queryDeclRef(functions[0]), uint64_t{5});
        for (std::size_t i = 0; i < definitions.size(); ++i) {
            const auto id = identity(i + 1, i + 10);
            DeclDb::addDeclIdentity(definitions[i], id);
            DeclDb::addForwardDeclaration(definitions[i]);
            expectQuery(queryDeclRef(definitions[i]), id);
        }
        expectQuery(queryDeclRef(functions[0]), identity(3, 12));
        EXPECT_TRUE(outputFiles().empty());
    }

    TEST_F(DeclDbTest, ResetClearsIdentitiesForwardHistoryAndVisitedDeclarations) {
        auto* context = parseCode("struct Registered {}; struct Forward {}; struct Visited {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 3u);
        const auto id = identity(7, 9);
        DeclDb::addDeclIdentity(records[0], id);
        DeclDb::addForwardDeclaration(records[1]);
        DeclDb::addDeclarationAsVisited(records[2]);
        DeclDb::serializeIfNeeded(records[2]);
        EXPECT_TRUE(outputFiles().empty());
        DeclDb::reset();
        EXPECT_EQ(DeclDb::queryDecl(id), nullptr);
        for (auto* record : records) {
            expectQuery(queryDeclRef(record), false);
            DeclDb::serializeIfNeeded(record);
            EXPECT_TRUE(queryDeclRef(record).has_decl_id());
        }
        EXPECT_EQ(outputFiles().size(), 3u);
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList());
    }

    template <typename T>
    class DeclDbRedeclarationTest : public DeclDbTest {
    protected:
        using Message = std::conditional_t<
            std::is_same_v<T, clang::RecordDecl>, ParserTypes::TLRecordDeclaration,
            std::conditional_t<std::is_same_v<T, clang::EnumDecl>, ParserTypes::TLEnumDeclaration,
                               std::conditional_t<std::is_same_v<T, clang::VarDecl>, ParserTypes::TLGlobalVariableDeclaration,
                                                  ParserTypes::TLFreeFunctionDeclaration>>>;

        static std::string_view source() {
            if constexpr (std::is_same_v<T, clang::RecordDecl>)
                return "struct Target; struct Target; struct Target {}; struct Target;";
            else if constexpr (std::is_same_v<T, clang::EnumDecl>)
                return "enum class Target; enum class Target; enum class Target {}; enum class Target;";
            else if constexpr (std::is_same_v<T, clang::VarDecl>)
                return "extern int Target; extern int Target; int Target = 42; extern int Target;";
            else
                return "void Target(); void Target(); void Target() {} void Target();";
        }
    };

    using ForwardKinds = ::testing::Types<clang::RecordDecl, clang::EnumDecl, clang::FunctionDecl, clang::VarDecl>;
    TYPED_TEST_SUITE(DeclDbRedeclarationTest, ForwardKinds);

    TYPED_TEST(DeclDbRedeclarationTest, SerializationPreservesOriginalCollisionException) {
        auto* first_context  = this->parseCode(this->source());
        auto* second_context = this->parseCode(this->source());
        ASSERT_NE(first_context, nullptr);
        ASSERT_NE(second_context, nullptr);
        const auto first  = declarations<TypeParam>(first_context->getTranslationUnitDecl());
        const auto second = declarations<TypeParam>(second_context->getTranslationUnitDecl());
        ASSERT_EQ(first.size(), 4u);
        ASSERT_EQ(second.size(), 4u);
        DeclDb::serializeIfNeeded(first[2]);
        const auto result = queryDeclRef(first[2]);
        ASSERT_TRUE(result.has_decl_id());

        // Capture the original message, including both declarations, before serialization handles it.
        std::string collision_message;
        try {
            DeclDb::addDeclIdentity(second[2], Hash{result.decl_id()});
            FAIL() << "Expected an identity collision";
        }
        catch (const UEMeta::DeclExceptionBase& error) {
            collision_message = error.what();
        }
        ASSERT_FALSE(collision_message.empty());

        try {
            DeclDb::serializeIfNeeded(second[2]);
            FAIL() << "Expected serialization to propagate the identity collision";
        }
        catch (const UEMeta::DeclException<>& error) {
            EXPECT_EQ(std::string{error.what()}, collision_message);
        }
    }

    TYPED_TEST(DeclDbRedeclarationTest, SerializationJoinsRedeclarationsToOneDefinitionInVisitationOrder) {
        auto* context = this->parseCode(this->source());
        ASSERT_NE(context, nullptr);
        const auto decls = declarations<TypeParam>(context->getTranslationUnitDecl());
        ASSERT_EQ(decls.size(), 4u);
        DeclDb::serializeIfNeeded(decls[0]);
        DeclDb::serializeIfNeeded(decls[0]); // Re-visiting the same AST node is a no-op.
        expectQuery(queryDeclRef(decls[2]), uint64_t{0});
        if constexpr (!std::is_base_of_v<clang::TagDecl, TypeParam>) {
            expectQuery(queryDeclRef(decls[0]), uint64_t{0});
        }
        else {
            expectQuery(queryTypeRef(*context, context->getCanonicalTagType(decls[0])), uint64_t{0});
        }
        DeclDb::serializeIfNeeded(decls[1]);
        expectQuery(queryDeclRef(decls[2]), uint64_t{1});
        if constexpr (!std::is_base_of_v<clang::TagDecl, TypeParam>) {
            expectQuery(queryDeclRef(decls[0]), uint64_t{1});
            expectQuery(queryDeclRef(decls[1]), uint64_t{1});
        }
        else {
            expectQuery(queryTypeRef(*context, context->getCanonicalTagType(decls[0])), uint64_t{1});
        }
        EXPECT_TRUE(this->outputFiles().empty());
        DeclDb::serializeIfNeeded(decls[2]);
        DeclDb::serializeIfNeeded(decls[2]);
        DeclDb::serializeIfNeeded(decls[3]); // A written redeclaration after the definition still counts.
        const auto id = std::is_same_v<TypeParam, clang::FunctionDecl> ? functionId("::Target")
                       : std::is_same_v<TypeParam, clang::VarDecl>   ? variableId("::Target")
                                                                    : enumId("Target");
        expectQuery(queryDeclRef(decls[2]), id);
        if constexpr (!std::is_base_of_v<clang::TagDecl, TypeParam>) {
            expectQuery(queryDeclRef(decls[0]), id);
        }
        else {
            expectQuery(queryTypeRef(*context, context->getCanonicalTagType(decls[0])), id);
        }
        EXPECT_EQ(DeclDb::queryDecl(id), decls[2]);
        const auto files = this->outputFiles();
        ASSERT_EQ(files.size(), 1u);
        typename TestFixture::Message definition;
        std::ifstream                 input{files[0], std::ios::binary};
        ASSERT_TRUE(definition.ParseFromIstream(&input));
        expectProto(definition.metadata(), metadata("::Target", id, 2));
        if constexpr (std::is_same_v<TypeParam, clang::VarDecl>) {
            expectVersioned(definition.default_value(), "42");
            expectVersioned(definition.storage_class(), ParserTypes::VAR_STORAGE_CLASS_UNSPECIFIED);
        }
        EXPECT_EQ(files[0], this->outputPath(definition.metadata(), std::string{UEMeta::TOP_LEVEL_EXT<typename TestFixture::Message>} + ".bin"));
        DeclDb::serializeForwardDeclarations();
        auto expected = this->forwardList(R"pb(
            forward_declarations { occurrence_indices: [0, 1, 3] }
        )pb");
        expected.mutable_forward_declarations(0)->mutable_type_id()->set_a(id.a);
        expected.mutable_forward_declarations(0)->mutable_type_id()->set_b(id.b);
        this->expectForwards(this->readForwardFile(), expected);
    }

    TEST_F(DeclDbTest, TemplateFunctionQueriesReturnForwardOccurrencesUntilDefinitionSerialization) {
        auto* context = parseCode(R"cpp(
            template<typename A, typename B> void fn(A a, B b);
            template<typename A, typename B> void fn(A a, B b);
            template<typename A, typename B> void fn(A a, B b) {}
            template<typename A, typename B> void fn(A a, B b);
        )cpp");
        ASSERT_NE(context, nullptr);
        std::vector<clang::FunctionDecl*> functions;
        for (auto* function_template : declarations<clang::FunctionTemplateDecl>(context->getTranslationUnitDecl()))
            functions.push_back(function_template->getTemplatedDecl());
        ASSERT_EQ(functions.size(), 4u);
        for (std::size_t i = 0; i < 2; ++i) {
            DeclDb::serializeIfNeeded(functions[i]);
            // Clang already knows the definition, but traversal has only reached its prototypes.
            for (const auto* function : functions)
                expectQuery(queryDeclRef(function), uint64_t{i});
        }
        EXPECT_TRUE(outputFiles().empty());
        DeclDb::serializeIfNeeded(functions[2]);
        DeclDb::serializeIfNeeded(functions[3]);
        const auto id = functionId("::fn", "(@0,@1)<typename,typename><> -> void");
        for (const auto* function : functions)
            expectQuery(queryDeclRef(function), id);
        EXPECT_EQ(DeclDb::queryDecl(id), functions[2]);
        DeclDb::serializeForwardDeclarations();
        auto expected = forwardList(R"pb(
            forward_declarations { occurrence_indices: [0, 1, 3] }
        )pb");
        id.putProtoHash(expected.mutable_forward_declarations(0)->mutable_type_id());
        expectForwards(readForwardFile(), expected);
    }

    TEST_F(DeclDbTest, RepeatedExternalVariablesWithoutDefinitionsSerializeOncePerIdentity) {
        auto* context = parseCode(R"cpp(
            extern int ordinary;
            extern int ordinary;
            extern thread_local int local;
            extern thread_local int local;
            template<typename T> extern T value;
            template<typename T> extern T value;
        )cpp");
        ASSERT_NE(context, nullptr);
        auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        for (auto* variable_template : declarations<clang::VarTemplateDecl>(context->getTranslationUnitDecl()))
            variables.push_back(variable_template->getTemplatedDecl());
        ASSERT_EQ(variables.size(), 6u);
        for (auto* variable : variables) {
            ASSERT_EQ(variable->getDefinition(), nullptr);
            DeclDb::serializeIfNeeded(variable);
            DeclDb::serializeIfNeeded(variable);
        }
        const std::vector<Hash> ids{variableId("::ordinary"), variableId("::local"), variableId("::value-@0<typename><>")};
        for (std::size_t i = 0; i < variables.size(); ++i) {
            const auto id = ids[i / 2];
            expectQuery(queryDeclRef(variables[i]), id);
            EXPECT_EQ(DeclDb::queryDecl(id), variables[i - i % 2]);
        }
        EXPECT_EQ(outputFiles().size(), 3u);
        // File names use identity, so also check that duplicate declarations did not overwrite the first occurrence.
        for (std::size_t i = 0; i < ids.size(); ++i) {
            ParserTypes::TLGlobalVariableDeclaration variable;
            std::ifstream                           input{outputPath(metadata("", ids[i], i), "var.bin"), std::ios::binary};
            ASSERT_TRUE(variable.ParseFromIstream(&input));
            expectVersioned(variable.metadata().occurrence_index(), i);
            EXPECT_FALSE(variable.has_default_value());
        }
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 3u);
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList());
    }

    TEST_F(DeclDbTest, ExternalVariableWithInitializerIsSerializedAsTheDefinition) {
        auto* context = parseCode("extern int value; extern int value = 7; extern int value; int zero_initialized;");
        ASSERT_NE(context, nullptr);
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(variables.size(), 4u);
        ASSERT_EQ(variables[1]->isThisDeclarationADefinition(), clang::VarDecl::Definition);
        ASSERT_EQ(variables[3]->isThisDeclarationADefinition(), clang::VarDecl::Definition);
        for (auto* variable : variables)
            DeclDb::serializeIfNeeded(variable);
        const auto id = variableId("::value");
        EXPECT_EQ(DeclDb::queryDecl(id), variables[1]);
        EXPECT_EQ(outputFiles().size(), 2u);
        ParserTypes::TLGlobalVariableDeclaration definition;
        std::ifstream                           input{outputPath(metadata("::value", id, 1), "var.bin"), std::ios::binary};
        ASSERT_TRUE(definition.ParseFromIstream(&input));
        expectProto(definition.metadata(), metadata("::value", id, 1));
        expectVersioned(definition.default_value(), "7");
        expectVersioned(definition.storage_class(), ParserTypes::VAR_STORAGE_CLASS_EXTERN);
        expectQuery(queryDeclRef(variables[3]), variableId("::zero_initialized"));
        DeclDb::serializeForwardDeclarations();
        auto expected = forwardList(R"pb(forward_declarations { occurrence_indices: [0, 2] })pb");
        id.putProtoHash(expected.mutable_forward_declarations(0)->mutable_type_id());
        expectForwards(readForwardFile(), expected);
    }

    TEST_F(DeclDbTest, IncompleteTagsAreSkippedButExternalFunctionsAndVariablesProduceMetadata) {
        auto* context = parseCode("struct Missing; enum class Opaque; void external(); extern int variable;");
        ASSERT_NE(context, nullptr);
        const auto records   = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto enums     = declarations<clang::EnumDecl>(context->getTranslationUnitDecl());
        const auto functions = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl());
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        ASSERT_EQ(enums.size(), 1u);
        ASSERT_EQ(functions.size(), 1u);
        ASSERT_EQ(variables.size(), 1u);
        DeclDb::serializeIfNeeded(records[0]);
        DeclDb::serializeIfNeeded(enums[0]);
        expectQuery(queryDeclRef(records[0]), false);
        expectQuery(queryDeclRef(enums[0]), false);
        EXPECT_TRUE(outputFiles().empty());
        DeclDb::serializeIfNeeded(functions[0]);
        DeclDb::serializeIfNeeded(variables[0]);
        DeclDb::serializeIfNeeded(functions[0]);
        DeclDb::serializeIfNeeded(variables[0]);
        EXPECT_EQ(outputFiles().size(), 2u);
        const auto                             function_metadata = metadata("::external", functionId("::external"), 0);
        const auto                             variable_metadata = metadata("::variable", variableId("::variable"), 1);
        ParserTypes::TLFreeFunctionDeclaration function;
        std::ifstream                          function_file{outputPath(function_metadata, "function.bin"), std::ios::binary};
        ASSERT_TRUE(function_file.is_open());
        ASSERT_TRUE(function.ParseFromIstream(&function_file));
        expectProto(function.metadata(), function_metadata);
        EXPECT_FALSE(function.common().has_inline_definition());
        ParserTypes::TLGlobalVariableDeclaration variable;
        std::ifstream                            variable_file{outputPath(variable_metadata, "var.bin"), std::ios::binary};
        ASSERT_TRUE(variable_file.is_open());
        ASSERT_TRUE(variable.ParseFromIstream(&variable_file));
        expectProto(variable.metadata(), variable_metadata);
        expectVersioned(variable.storage_class(), ParserTypes::VAR_STORAGE_CLASS_EXTERN);
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList());
    }

    TEST_F(DeclDbTest, SystemAndStdDeclarationsAreHeaderReferencesAndDoNotSerialize) {
        const std::vector<std::string> sources{"namespace std { struct Record {}; enum Enum { Value }; void function() {} int variable; }",
                                               "# 1 \"library.hpp\" 3\nstruct Record {}; enum Enum { Value }; void function() {} int variable;"};
        for (const auto& source : sources) {
            DeclDb::reset(); // Each source registers its own declaration with the same test identity.
            auto* context = parseCode(source, "vendor/library.hpp");
            ASSERT_NE(context, nullptr);
            clang::DeclContext* scope      = context->getTranslationUnitDecl();
            const auto          namespaces = declarations<clang::NamespaceDecl>(scope);
            if (!namespaces.empty())
                scope = namespaces[0];
            const auto records   = declarations<clang::RecordDecl>(scope);
            const auto enums     = declarations<clang::EnumDecl>(scope);
            const auto functions = declarations<clang::FunctionDecl>(scope);
            const auto variables = declarations<clang::VarDecl>(scope);
            ASSERT_EQ(records.size(), 1u);
            ASSERT_EQ(enums.size(), 1u);
            ASSERT_EQ(functions.size(), 1u);
            ASSERT_EQ(variables.size(), 1u);
            DeclDb::serializeIfNeeded(records[0]);
            DeclDb::serializeIfNeeded(enums[0]);
            DeclDb::serializeIfNeeded(functions[0]);
            DeclDb::serializeIfNeeded(variables[0]);
            for (const clang::Decl* decl : std::vector<clang::Decl*>{records[0], enums[0], functions[0], variables[0]})
                expectQuery(queryDeclRef(decl), llvm::StringRef{"library.hpp"});
            const auto type = context->getCanonicalTagType(records[0]);
            DeclDb::addForwardDeclaration(records[0]);
            expectQuery(queryTypeRef(*context, type), llvm::StringRef{"library.hpp"});
            DeclDb::addDeclIdentity(records[0], identity(13, 17));
            expectQuery(queryTypeRef(*context, type), identity(13, 17));
        }
        EXPECT_TRUE(outputFiles().empty());
    }

    TEST_F(DeclDbTest, WhitelistFiltersDeclarationsAndPreservesExternalHeaderReferences) {
        const auto output = Config::getConfig().getOutputDirectory().getUnderlyingPath();
        const auto project = output / "project";
        const auto vendor = output / "project-vendor";
        const auto support = output / "support";
        std::filesystem::create_directories(project);
        std::filesystem::create_directories(vendor);
        std::filesystem::create_directories(support);
        std::ofstream{support / "types.hpp"} << "struct Support {};";
        std::ofstream{vendor / "vendor.hpp"} << R"cpp(
            struct Vendor {};
            template<class T> struct VendorTemplate {};
            enum VendorEnum { Value };
            void vendorFunction() {}
            int vendorVariable;
            static struct { int value; } vendorObject;
            #define DECLARE_LOCAL struct Generated {};
        )cpp";
        std::ofstream{vendor / "members.inc"} << "int includedField; struct IncludedNested {}; struct { int value; } includedAnon;";
        std::ofstream{vendor / "enumerators.inc"} << "IncludedValue,";
        std::ofstream{project / "platform.hpp"} << "#pragma clang system_header\nstruct System {};\n";

        struct ResetWhitelist {
            ~ResetWhitelist() {
                DeclDb::setPreprocessingRecord(nullptr);
                Config::getConfig().setWhitelistSubpathsForTesting({});
            }
        } reset_whitelist;
        Config::getConfig().setWhitelistSubpathsForTesting({project, support});

        auto* context = parseCode(R"cpp(
            #define VENDOR_HEADER(file) file
            #include VENDOR_HEADER(\
                "../project-vendor/vendor.hpp")
            #include "./platform.hpp"
            #include "../support/types.hpp"
            DECLARE_LOCAL
            decltype(vendorObject) localGlobal;
            struct Local {
                Vendor* vendor;
                VendorTemplate<int>* pending;
                System* system;
                decltype(vendorObject) anonymousReference;
                Support support;
                #include "../project-vendor/members.inc"
                enum Kind {
                    LocalValue,
                    #include "../project-vendor/enumerators.inc"
                };
            };
        )cpp", (project / "main.cpp").generic_string(), {"-Xclang", "-detailed-preprocessing-record"});
        ASSERT_NE(context, nullptr);
        DeclDb::setPreprocessingRecord(getLastPreprocessor().getPreprocessingRecord());
        auto* scope = context->getTranslationUnitDecl();
        for (auto* record : declarations<clang::RecordDecl>(scope))
            DeclDb::serializeIfNeeded(record);
        for (auto* enumeration : declarations<clang::EnumDecl>(scope))
            DeclDb::serializeIfNeeded(enumeration);
        for (auto* function : declarations<clang::FunctionDecl>(scope))
            DeclDb::serializeIfNeeded(function);
        for (auto* variable : declarations<clang::VarDecl>(scope))
            DeclDb::serializeIfNeeded(variable);
        const auto local = declarations<clang::RecordDecl>(scope, "Local");
        ASSERT_EQ(local.size(), 1u);
        ASSERT_EQ(outputFiles().size(), 9u); // Four records, one enum, one variable, and three source directories.

        const auto read = [](const clang::Decl* decl, std::string_view extension, auto& message) {
            const auto identity = queryDeclRef(decl);
            ASSERT_TRUE(identity.has_decl_id());
            ParserTypes::DeclarationMetadata metadata;
            *metadata.mutable_decl_id() = identity.decl_id();
            std::ifstream input{outputPath(metadata, extension), std::ios::binary};
            ASSERT_TRUE(message.ParseFromIstream(&input));
        };
        ParserTypes::TLRecordDeclaration record;
        ASSERT_NO_FATAL_FAILURE(read(local.front(), "record.bin", record));
        ASSERT_EQ(record.fields_size(), 7);
        expectVersioned(record.fields(0).type_ref().type_ref().header(), "../project-vendor/vendor.hpp");
        expectVersioned(record.fields(1).type_ref().type_ref().header(), "../project-vendor/vendor.hpp");
        expectVersioned(record.fields(2).type_ref().type_ref().header(), "./platform.hpp");
        expectVersioned(record.fields(3).type_ref().type_ref().header(), "../project-vendor/vendor.hpp");
        EXPECT_TRUE(record.fields(4).type_ref().type_ref().has_decl_id());
        EXPECT_EQ(record.fields(5).name(), "includedField");
        EXPECT_TRUE(record.fields(6).type_ref().has_anon_record());

        const auto globals = declarations<clang::VarDecl>(scope, "localGlobal");
        ASSERT_EQ(globals.size(), 1u);
        ParserTypes::TLGlobalVariableDeclaration global;
        ASSERT_NO_FATAL_FAILURE(read(globals.front(), "var.bin", global));
        expectVersioned(global.type_ref().type_ref().header(), "../project-vendor/vendor.hpp");

        const auto kind = declarations<clang::EnumDecl>(local.front(), "Kind");
        ASSERT_EQ(kind.size(), 1u);
        ParserTypes::TLEnumDeclaration enumeration;
        ASSERT_NO_FATAL_FAILURE(read(kind.front(), "enum.bin", enumeration));
        ASSERT_EQ(enumeration.enumerators_size(), 2);
        EXPECT_EQ(enumeration.enumerators(1).name(), "IncludedValue");
    }

    TEST_F(DeclDbTest, FunctionLocalDeclarationsAndClassMembersDoNotProduceTopLevelFiles) {
        auto* context = parseCode(R"cpp(
            struct Owner { static int member; void method(); };
            void function(int parameter) {
                struct Local { struct Nested {}; enum Kind { Value }; };
                enum LocalEnum { Item };
                static int local;
            }
        )cpp");
        ASSERT_NE(context, nullptr);
        const auto owners    = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto functions = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl(), "function");
        ASSERT_EQ(owners.size(), 1u);
        ASSERT_EQ(functions.size(), 1u);
        unsigned   checked = 0;
        const auto skip    = [&](this auto self, clang::DeclContext* scope) -> void {
            for (auto* decl : scope->decls()) {
                SCOPED_TRACE(llvm::cast<clang::NamedDecl>(decl)->getNameAsString());
                if (auto* record = llvm::dyn_cast<clang::RecordDecl>(decl)) {
                    DeclDb::serializeIfNeeded(record);
                    if (!record->isImplicit()) {
                        ++checked;
                        self(record);
                    }
                }
                else if (auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(decl)) {
                    DeclDb::serializeIfNeeded(enumeration);
                    ++checked;
                }
                else if (auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
                    DeclDb::serializeIfNeeded(function);
                    ++checked;
                }
                else if (auto* variable = llvm::dyn_cast<clang::VarDecl>(decl)) {
                    DeclDb::serializeIfNeeded(variable);
                    ++checked;
                }
                expectQuery(queryDeclRef(decl), false);
            }
        };
        skip(owners[0]);
        skip(functions[0]);
        EXPECT_EQ(checked, 8u); // Two members, parameter, two records, two enums and local variable.
        EXPECT_TRUE(outputFiles().empty());
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 0u);
    }

    TEST_F(DeclDbTest, ExternalFunctionDeclaredInABlockRetainsItsNamespaceIdentity) {
        auto* context = parseCode("void owner() { extern void external(); }");
        ASSERT_NE(context, nullptr);
        const auto owners = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(owners.size(), 1u);
        const auto functions = declarations<clang::FunctionDecl>(owners[0]);
        ASSERT_EQ(functions.size(), 1u);
        ASSERT_EQ(functions[0]->getLexicalDeclContext(), owners[0]);
        ASSERT_EQ(functions[0]->getDeclContext(), context->getTranslationUnitDecl());
        DeclDb::serializeIfNeeded(functions[0]);
        expectQuery(queryDeclRef(functions[0]), functionId("::external"));
        const auto files = outputFiles();
        ASSERT_EQ(files.size(), 1u);
        ParserTypes::TLFreeFunctionDeclaration function;
        std::ifstream                          input{files[0], std::ios::binary};
        ASSERT_TRUE(function.ParseFromIstream(&input));
        expectProto(function.metadata(), metadata("::external", functionId("::external"), 0));
    }

    TEST_F(DeclDbTest, ImplicitRecordEnumFunctionAndVariableInstantiationsDoNotSerialize) {
        auto* context = parseCode(R"cpp(
            template<class T> struct Box { enum class Kind { Value }; };
            template<class T> T function(T value) { return value; }
            template<class T> int variable = 0;
            Box<int> box;
            Box<int>::Kind kind = Box<int>::Kind::Value;
            int result = function(1) + variable<int>;
        )cpp");
        ASSERT_NE(context, nullptr);
        const auto boxes     = declarations<clang::VarDecl>(context->getTranslationUnitDecl(), "box");
        const auto kinds     = declarations<clang::VarDecl>(context->getTranslationUnitDecl(), "kind");
        const auto functions = declarations<clang::FunctionTemplateDecl>(context->getTranslationUnitDecl());
        const auto templates = declarations<clang::VarTemplateDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(boxes.size(), 1u);
        ASSERT_EQ(kinds.size(), 1u);
        ASSERT_EQ(functions.size(), 1u);
        ASSERT_EQ(templates.size(), 1u);
        auto* record      = boxes[0]->getType()->getAsCXXRecordDecl();
        auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(kinds[0]->getType()->getAsTagDecl());
        ASSERT_NE(record, nullptr);
        ASSERT_NE(enumeration, nullptr);
        ASSERT_EQ(record->getTemplateSpecializationKind(), clang::TSK_ImplicitInstantiation);
        ASSERT_EQ(enumeration->getTemplateSpecializationKind(), clang::TSK_ImplicitInstantiation);
        ASSERT_EQ(std::distance(functions[0]->spec_begin(), functions[0]->spec_end()), 1);
        ASSERT_EQ(std::distance(templates[0]->spec_begin(), templates[0]->spec_end()), 1);
        auto* function = *functions[0]->spec_begin();
        auto* variable = *templates[0]->spec_begin();
        ASSERT_EQ(function->getTemplateSpecializationKind(), clang::TSK_ImplicitInstantiation);
        ASSERT_EQ(variable->getTemplateSpecializationKind(), clang::TSK_ImplicitInstantiation);
        DeclDb::serializeIfNeeded(static_cast<clang::RecordDecl*>(record));
        DeclDb::serializeIfNeeded(enumeration);
        DeclDb::serializeIfNeeded(function);
        DeclDb::serializeIfNeeded(variable);
        for (const auto* decl : std::vector<clang::Decl*>{record, enumeration, function, variable})
            expectQuery(queryDeclRef(decl), false);
        EXPECT_TRUE(outputFiles().empty());
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 0u);
    }

    TEST_F(DeclDbTest, TypeQueriesReturnTheCanonicalUnwrappedTypeWithoutCreatingState) {
        auto* context = parseCode(R"cpp(
            struct Node {};
            using Alias = const Node;
            extern Alias* const (&nodes)[3];
            extern int (&numbers)[2];
            void (*callback)();
            int Node::* member;
            template<class T> struct Dependent { T value; typename T::type nested; };
        )cpp");
        ASSERT_NE(context, nullptr);
        const auto records   = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        const auto templates = declarations<clang::ClassTemplateDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        ASSERT_EQ(variables.size(), 4u);
        ASSERT_EQ(templates.size(), 1u);
        clang::QualType unwrapped;
        expectQuery(queryTypeRef(*context, variables[0]->getType(), &unwrapped), false);
        EXPECT_TRUE(context->hasSameType(unwrapped, context->getCanonicalTagType(records[0]).withConst()));
        DeclDb::addForwardDeclaration(records[0]);
        expectQuery(queryTypeRef(*context, variables[0]->getType()), uint64_t{0});
        DeclDb::addDeclIdentity(records[0], identity(11, 12));
        expectQuery(queryTypeRef(*context, variables[0]->getType()), identity(11, 12));
        expectQuery(queryTypeRef(*context, variables[1]->getType(), &unwrapped), true);
        EXPECT_EQ(unwrapped, context->IntTy);
        expectQuery(queryTypeRef(*context, variables[2]->getType(), &unwrapped), false);
        EXPECT_TRUE(unwrapped->isFunctionType());
        expectQuery(queryTypeRef(*context, variables[3]->getType(), &unwrapped), false);
        EXPECT_TRUE(unwrapped->isMemberPointerType());
        const auto fields = declarations<clang::FieldDecl>(templates[0]->getTemplatedDecl());
        ASSERT_EQ(fields.size(), 2u);
        for (auto* field : fields)
            expectQuery(queryTypeRef(*context, field->getType()), true);
        const auto dependent_type = context->getCanonicalTagType(templates[0]->getTemplatedDecl());
        expectQuery(queryTypeRef(*context, dependent_type), true);
        DeclDb::addDeclIdentity(templates[0]->getTemplatedDecl(), identity(21, 22));
        expectQuery(queryTypeRef(*context, dependent_type), identity(21, 22));
        EXPECT_TRUE(outputFiles().empty());
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 1u);
    }

    TEST_F(DeclDbTest, InstantiatedTypesUseTheSelectedSourcePatternEvenWhenGeneratedIdentitiesExist) {
        auto* context = parseCode(R"cpp(
            template<class T> struct Box {};
            template<class T> struct Box<T*> {};
            template<> struct Box<char> {};
            template struct Box<long>;
            extern template struct Box<short>;
            Box<int> primary;
            Box<int*> partial;
            Box<char> explicit_specialization;
            Box<long> explicit_instantiation;
            Box<short> extern_instantiation;
        )cpp");
        ASSERT_NE(context, nullptr);
        const auto templates = declarations<clang::ClassTemplateDecl>(context->getTranslationUnitDecl());
        const auto partials  = declarations<clang::ClassTemplatePartialSpecializationDecl>(context->getTranslationUnitDecl());
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(templates.size(), 1u);
        ASSERT_EQ(partials.size(), 1u);
        ASSERT_EQ(variables.size(), 5u);
        const std::vector<clang::CXXRecordDecl*> targets{templates[0]->getTemplatedDecl(), partials[0], variables[2]->getType()->getAsCXXRecordDecl(),
                                                         templates[0]->getTemplatedDecl(), templates[0]->getTemplatedDecl()};
        uint64_t late_index = 0;
        for (std::size_t i : {0u, 1u, 3u, 4u}) {
            SCOPED_TRACE(variables[i]->getNameAsString());
            auto* generated = variables[i]->getType()->getAsCXXRecordDecl();
            ASSERT_NE(generated, nullptr);
            ASSERT_EQ(generated->getTemplateInstantiationPattern(), targets[i]);
            DeclDb::addDeclIdentity(generated, identity(100 + i, 200 + i));
            // The late reference can resolve once the source pattern's identity is registered.
            expectLateIndex(queryTypeRef(*context, variables[i]->getType()), late_index++);
        }
        const std::vector<Hash> ids{identity(1, 2), identity(3, 4), identity(5, 6), identity(1, 2), identity(1, 2)};
        for (std::size_t i = 0; i < 3; ++i)
            DeclDb::addDeclIdentity(targets[i], ids[i]);
        for (std::size_t i = 0; i < variables.size(); ++i) {
            SCOPED_TRACE(variables[i]->getNameAsString());
            clang::QualType unwrapped;
            expectQuery(queryTypeRef(*context, variables[i]->getType(), &unwrapped), ids[i]);
            EXPECT_EQ(unwrapped, variables[i]->getType().getCanonicalType());
        }
        EXPECT_TRUE(outputFiles().empty());
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 0u);
    }

    TEST_F(DeclDbTest, LateTypesResolveToTheSelectedPrimaryOrPartialInQueueOrder) {
        const ScopedSerializationFormat format(Format::Json);
        auto* context = parseCode(R"cpp(
            template<class T> struct Box {};
            template<class T> struct Box<T*> {};
            template<class T> struct Box<T**> {};
            struct Holder {
                static Box<int> primary;
                static Box<int**> partial;
                static Box<long*> already_selected;
            };
            static_assert(sizeof(Box<long*>) > 0);
        )cpp");
        ASSERT_NE(context, nullptr);
        auto* tu = context->getTranslationUnitDecl();
        const auto templates = declarations<clang::ClassTemplateDecl>(tu);
        const auto partials = declarations<clang::ClassTemplatePartialSpecializationDecl>(tu);
        const auto holders = declarations<clang::CXXRecordDecl>(tu, "Holder");
        ASSERT_EQ(templates.size(), 1u);
        ASSERT_EQ(partials.size(), 2u);
        ASSERT_EQ(holders.size(), 1u);
        const auto members = declarations<clang::VarDecl>(holders[0]);
        ASSERT_EQ(members.size(), 3u);
        auto* sema = getLastSema();
        ASSERT_NE(sema, nullptr);

        DeclDb::addDeclIdentity(templates[0]->getTemplatedDecl(), identity(1, 2));
        DeclDb::addDeclIdentity(partials[1], identity(5, 6));
        for (std::size_t i = 0; i < members.size(); ++i) {
            expectLateIndex(queryTypeRef(*context, members[i]->getType()), i);
            auto* record = members[i]->getType()->getAsCXXRecordDecl();
            ASSERT_NE(record, nullptr);
            EXPECT_EQ(record->getTemplateInstantiationPattern(), i < 2 ? nullptr : partials[0]);
        }

        DeclDb::addDeclIdentity(partials[0], identity(3, 4));
        DeclDb::serializeLateDeclarations(sema);
        DeclDb::awaitPendingSerializations();
        const auto late = readLateFile();
        ASSERT_EQ(late.decl_ids_size(), 3);
        expectId(late.decl_ids(0), identity(1, 2));
        expectId(late.decl_ids(1), identity(5, 6));
        expectId(late.decl_ids(2), identity(3, 4));

        DeclDb::serializeLateDeclarations(sema);
        DeclDb::awaitPendingSerializations();
        EXPECT_EQ(readLateFile().decl_ids_size(), 0);
    }

    TEST_F(DeclDbTest, LateTypesKeepTheirSlotsWhenCompletionFails) {
        const ScopedSerializationFormat format(Format::Binary);
        auto* context = parseCode(R"cpp(
            template<class T> struct Invalid { static_assert(sizeof(T) == 0); };
            template<class T> struct Undefined;
            extern Undefined<int> undefined;
            extern Invalid<int> invalid;
        )cpp");
        ASSERT_NE(context, nullptr);
        auto* sema = getLastSema();
        ASSERT_NE(sema, nullptr);

        auto* tu = context->getTranslationUnitDecl();
        const auto templates = declarations<clang::ClassTemplateDecl>(tu);
        const auto variables = declarations<clang::VarDecl>(tu);
        ASSERT_EQ(templates.size(), 2u);
        ASSERT_EQ(variables.size(), 2u);
        expectLateIndex(queryTypeRef(*context, variables[1]->getType()), 0);
        DeclDb::reset();
        DeclDb::addDeclIdentity(templates[0]->getTemplatedDecl(), identity(1, 2));

        expectLateIndex(queryTypeRef(*context, variables[0]->getType()), 0);
        expectLateIndex(queryTypeRef(*context, variables[1]->getType()), 1);
        DeclDb::serializeLateDeclarations(sema);
        DeclDb::awaitPendingSerializations();
        const auto late = readLateFile();
        ASSERT_EQ(late.decl_ids_size(), 2);
        expectId(late.decl_ids(0), Hash{});
        expectId(late.decl_ids(1), identity(1, 2));
        EXPECT_FALSE(context->getDiagnostics().hasErrorOccurred());
        EXPECT_FALSE(context->getDiagnostics().getSuppressAllDiagnostics());
    }

    TEST_F(DeclDbTest, InstantiatedMemberEnumUsesItsSourceEnumsForwardOccurrenceAndIdentity) {
        auto* context = parseCode(R"cpp(
            template<class T> struct Box { enum class Kind { Value }; };
            Box<int>::Kind kind = Box<int>::Kind::Value;
        )cpp");
        ASSERT_NE(context, nullptr);
        const auto templates = declarations<clang::ClassTemplateDecl>(context->getTranslationUnitDecl());
        const auto variables = declarations<clang::VarDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(templates.size(), 1u);
        ASSERT_EQ(variables.size(), 1u);
        const auto enums = declarations<clang::EnumDecl>(templates[0]->getTemplatedDecl());
        ASSERT_EQ(enums.size(), 1u);
        const auto type      = variables[0]->getType();
        auto*      generated = llvm::dyn_cast<clang::EnumDecl>(type->getAsTagDecl());
        ASSERT_NE(generated, nullptr);
        ASSERT_EQ(generated->getTemplateInstantiationPattern(), enums[0]);
        DeclDb::addDeclIdentity(generated, identity(101, 102));
        expectQuery(queryTypeRef(*context, type), false);
        DeclDb::addForwardDeclaration(enums[0]);
        expectQuery(queryTypeRef(*context, type), uint64_t{0});
        DeclDb::addDeclIdentity(enums[0], identity(1, 2));
        expectQuery(queryTypeRef(*context, type), identity(1, 2));
        EXPECT_TRUE(outputFiles().empty());
    }

    class DeclDbForwardFileTest : public DeclDbTest, public ::testing::WithParamInterface<Format> {};

    TEST_P(DeclDbForwardFileTest, EmptyDatabaseWritesAReadableEmptyList) {
        const ScopedSerializationFormat format{GetParam()};
        DeclDb::serializeForwardDeclarations();
        ASSERT_TRUE(std::filesystem::is_regular_file(forwardPath()));
        EXPECT_EQ(outputFiles(), std::vector<std::filesystem::path>{forwardPath()});
        // Even an empty list carries the source version.
        expectForwards(readForwardFile(), forwardList());
    }

    TEST_P(DeclDbForwardFileTest, GroupsAllOccurrencesByFullIdentityAndPreservesTheirOrder) {
        const ScopedSerializationFormat format{GetParam()};
        auto*                           context = parseCode("struct Record {}; enum class Enum {}; void function() {} struct Unreferenced {};");
        ASSERT_NE(context, nullptr);
        const auto records   = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        const auto enums     = declarations<clang::EnumDecl>(context->getTranslationUnitDecl());
        const auto functions = declarations<clang::FunctionDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 2u);
        ASSERT_EQ(enums.size(), 1u);
        ASSERT_EQ(functions.size(), 1u);
        // Include values beyond double's exact integer range, with a shared first
        // hash half, so JSON conversion and grouping must preserve both halves.
        DeclDb::addDeclIdentity(records[0], identity(9007199254740993ULL, 18446744073709551615ULL));
        DeclDb::addDeclIdentity(enums[0], identity(9007199254740993ULL, 23));
        DeclDb::addDeclIdentity(functions[0], identity(31, 37));
        DeclDb::addDeclIdentity(records[1], identity(41, 43));
        DeclDb::addForwardDeclaration(records[0]);
        DeclDb::addForwardDeclaration(functions[0]);
        DeclDb::addForwardDeclaration(records[0]);
        DeclDb::addForwardDeclaration(enums[0]);
        DeclDb::addForwardDeclaration(functions[0]);
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList(R"pb(
            forward_declarations { type_id { a: 9007199254740993 b: 18446744073709551615 } occurrence_indices: [0, 2] }
            forward_declarations { type_id { a: 9007199254740993 b: 23 } occurrence_indices: 3 }
            forward_declarations { type_id { a: 31 b: 37 } occurrence_indices: [1, 4] }
        )pb"));
        EXPECT_EQ(outputFiles(), std::vector<std::filesystem::path>{forwardPath()});
    }

    TEST_P(DeclDbForwardFileTest, UnresolvedDefinitionsAreOmittedWithoutLosingTheirHistory) {
        const ScopedSerializationFormat format{GetParam()};
        auto*                           context = parseCode("struct Known {}; struct Pending {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 2u);
        DeclDb::addForwardDeclaration(records[0]);
        DeclDb::addForwardDeclaration(records[1]);
        DeclDb::addForwardDeclaration(records[1]);
        DeclDb::addDeclIdentity(records[0], identity(1, 2));
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList(R"pb(
            forward_declarations { type_id { a: 1 b: 2 } occurrence_indices: 0 }
        )pb"));
        expectQuery(queryDeclRef(records[1]), uint64_t{2});
        DeclDb::addDeclIdentity(records[1], identity(3, 4));
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList(R"pb(
            forward_declarations { type_id { a: 1 b: 2 } occurrence_indices: 0 }
            forward_declarations { type_id { a: 3 b: 4 } occurrence_indices: [1, 2] }
        )pb"));
    }

    TEST_P(DeclDbForwardFileTest, RepeatedWritesDoNotAppendOrConsumeOccurrencesAndResetTruncatesTheFile) {
        const ScopedSerializationFormat format{GetParam()};
        auto*                           context = parseCode("struct Record {};");
        ASSERT_NE(context, nullptr);
        const auto records = declarations<clang::RecordDecl>(context->getTranslationUnitDecl());
        ASSERT_EQ(records.size(), 1u);
        DeclDb::addDeclIdentity(records[0], identity(5, 6));
        DeclDb::addForwardDeclaration(records[0]);
        const auto expected = forwardList(R"pb(
            forward_declarations { type_id { a: 5 b: 6 } occurrence_indices: 0 }
        )pb");
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), expected);
        const auto size = std::filesystem::file_size(forwardPath());
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), expected);
        EXPECT_EQ(std::filesystem::file_size(forwardPath()), size);
        EXPECT_EQ(UEMeta::allocateDeclOccurrence(), 1u);
        DeclDb::reset();
        DeclDb::serializeForwardDeclarations();
        expectForwards(readForwardFile(), forwardList());
        EXPECT_LT(std::filesystem::file_size(forwardPath()), size);
    }

    TEST_P(DeclDbForwardFileTest, FileOpenFailureThrowsAndCanBeRetried) {
        const ScopedSerializationFormat format{GetParam()};
        ASSERT_TRUE(std::filesystem::create_directory(forwardPath()));
        EXPECT_THROW(DeclDb::serializeForwardDeclarations(), std::runtime_error);
        ASSERT_TRUE(std::filesystem::remove(forwardPath()));
        EXPECT_NO_THROW(DeclDb::serializeForwardDeclarations());
        expectForwards(readForwardFile(), forwardList());
    }

    INSTANTIATE_TEST_SUITE_P(Formats, DeclDbForwardFileTest, ::testing::Values(Format::Binary, Format::Json),
                             [](const ::testing::TestParamInfo<Format>& info) { return info.param == Format::Json ? "Json" : "Binary"; });
} // namespace
