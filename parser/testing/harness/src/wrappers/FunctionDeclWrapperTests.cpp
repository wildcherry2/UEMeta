#include "CallableTest.hpp"
#include "UEMeta/clang/wrappers/FunctionDeclWrapper.hpp"

namespace {
    using namespace UEMeta::Testing;
    using UEMeta::FunctionDeclWrapper;
    using FunctionMessage = ParserTypes::TLFreeFunctionDeclaration;

    class FunctionDeclWrapperTest : public CallableTest {
    protected:
        FunctionMessage* serialize(const clang::FunctionDecl* declaration) const {
            return FunctionDeclWrapper{declaration, arena}.toIntermediateRepresentation();
        }

        static FunctionMessage expectedFunction(std::string_view name, std::string_view signature, uint64_t occurrence,
                                                const ParserTypes::FunctionCommon& traits, std::string_view documentation = "") {
            FunctionMessage expected;
            *expected.mutable_metadata() = metadata(name, functionId(name, signature), occurrence, documentation);
            *expected.mutable_common()   = traits;
            return expected;
        }
    };

    TEST_F(FunctionDeclWrapperTest, DeclarationPreservesCompleteMetadataOrderedParametersDefaultsAndIdentity) {
        const auto functions = parse(R"cpp(namespace Outer::Inner {
            /// Function documentation.
            long compute(int count, const char* label = "result");
        })cpp");
        ASSERT_EQ(functions.size(), 1u);
        const auto* message = serialize(functions[0]);
        EXPECT_EQ(message->GetArena(), arena.get());
        auto traits              = common(ParserTypes::FUNCTION_KIND_FREE, "long");
        *traits.add_parameters() = parameter("count", "int");
        *traits.add_parameters() = parameter("label", "const char *", "\"result\"");
        expectProto(*message, expectedFunction("::Outer::Inner::compute", "(int,const char *)", 0, traits, "/// Function documentation."));
        const auto id       = functionId("::Outer::Inner::compute", "(int,const char *)");
        ParserTypes::TypeRef resolved;
        UEMeta::DeclDb::queryDeclIdentity(functions[0], resolved);
        ASSERT_TRUE(resolved.has_decl_id());
        expectId(resolved.decl_id(), id);
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(id), functions[0]);
    }

    TEST_F(FunctionDeclWrapperTest, FileScopeAnonymousNamespaceAppearsInDisplayNames) {
        const auto functions = parse(R"cpp(namespace {
            void hidden();
            template<class T> void hiddenTemplate(T value);
        })cpp");
        ASSERT_EQ(functions.size(), 2u);
        const auto* ordinary = serialize(functions[0]);
        const auto* templated = serialize(functions[1]);
        expectProto(ordinary->metadata(), metadata("(anonymous namespace)::hidden", functionId("::hidden"), 0));
        expectProto(templated->metadata(),
                    metadata("(anonymous namespace)::hiddenTemplate",
                             functionId("::hiddenTemplate", "(@0)<typename><> -> void"), 1));
    }

    TEST_F(FunctionDeclWrapperTest, AnonymousNamespacesDoNotAffectFunctionNamesOrParameterTypesInIds) {
        const auto identity = [this](std::string_view source) {
            UEMeta::DeclDb::reset();
            const auto functions = parse(source);
            if (functions.size() != 1u) {
                ADD_FAILURE() << "Expected a single function";
                return UEMeta::Hash{};
            }
            return UEMeta::Hash{serialize(functions.front())->metadata().decl_id()};
        };
        const auto global = identity("struct A { struct B {}; }; void use(A::B*);");
        EXPECT_EQ(identity("namespace { namespace { struct A { struct B {}; }; void use(A::B*); } }"), global);

        const auto named = identity("namespace N { struct A { struct B {}; }; void use(A::B*); }");
        EXPECT_EQ(identity("namespace N { namespace { struct A { struct B {}; }; void use(A::B*); } }"), named);
        EXPECT_EQ(identity("namespace { namespace N { struct A { struct B {}; }; void use(A::B*); } }"), named);
        EXPECT_NE(named, global);
    }

    TEST_F(FunctionDeclWrapperTest, AttachedTagTypesKeepTheirIdsWhenMovedAndDistinguishNestedTypes) {
        const std::string source = R"cpp(namespace N {
            struct {
                struct { struct Item {}; } left;
                struct { struct Item {}; } right;
                enum { First } kind;
            } value;
            template<class... T> struct Types {};
            void pick(decltype(value));
            void pick(decltype(value.kind));
            void pick(Types<decltype(value.left)::Item, decltype(value.right)::Item>);
            void pick(Types<decltype(value.right)::Item, decltype(value.left)::Item>);
        })cpp";
        const auto identities = [this](std::string_view code) {
            UEMeta::DeclDb::reset();
            std::vector<UEMeta::Hash> ids;
            for (const auto* function : parse(code))
                ids.emplace_back(serialize(function)->metadata().decl_id());
            return ids;
        };
        const auto original = identities(source);
        ASSERT_EQ(original.size(), 4u);
        EXPECT_EQ(original[0], functionId("::N::pick", "(decltype(::N::value))"));
        EXPECT_EQ(original[1], functionId("::N::pick", "(decltype(::N::value.kind))"));
        EXPECT_EQ(original[2], functionId("::N::pick", "(N::Types<decltype(::N::value.left)::Item, decltype(::N::value.right)::Item>)"));
        EXPECT_NE(original[3], original[2]);
        EXPECT_EQ(identities("\n\n" + source), original);
    }

    TEST_F(FunctionDeclWrapperTest, AttachedTagHashesUseTheDeclaratorNameAndTheActualParameterType) {
        const std::string signatures = R"cpp(
            template<class T> struct Wrap {};
            void pick(Value);
            void pick(Value*);
            void pick(Wrap<Value>);
            void member(decltype(Value::child));
        )cpp";
        const auto object = parse("struct { struct { int member; } child; } value; using Value = decltype(value);" + signatures);
        const auto pointer = parse(R"cpp(
            template<class T> struct Pointee;
            template<class T> struct Pointee<const T*> { using Type = T; };
            const struct { struct { int member; } child; } *value;
            using Value = Pointee<decltype(value)>::Type;
        )cpp" + signatures);
        ASSERT_EQ(object.size(), 4u);
        ASSERT_EQ(pointer.size(), 4u);
        const std::vector expected{
            functionId("::pick", "(decltype(::value))"), functionId("::pick", "(decltype(::value) *)"),
            functionId("::pick", "(Wrap<decltype(::value)>)"), functionId("::member", "(decltype(::value.child))")};
        for (const auto& functions : {object, pointer}) {
            UEMeta::DeclDb::reset();
            for (std::size_t i = 0; i < functions.size(); ++i)
                expectId(serialize(functions[i])->metadata().decl_id(), expected[i]);
        }
    }

    TEST_F(FunctionDeclWrapperTest, ReturnTypeSerializationKeepsClangsUnnamedTypeSpelling) {
        const auto functions = parse(R"cpp(
            struct { int value; } global;
            auto make_global() { return global; }
            auto make_local() { struct { int value; } local{}; return local; }
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        for (const auto* function : functions) {
            const auto& type = serialize(function)->common().return_type().type_name();
            ASSERT_EQ(type.versions_size(), 1);
            EXPECT_NE(type.versions(0).value().find("(unnamed"), std::string::npos);
        }
    }

    TEST_F(FunctionDeclWrapperTest, DistinguishesStorageClassesIncludingCLinkageDeclarations) {
        const auto functions = parse(R"cpp(
            void ordinary(); static void internal(); extern void external();
            extern "C" { extern void c_function(); void c_block(); }
            extern "C" void c_linkage_only();
        )cpp");
        ASSERT_EQ(functions.size(), 6u);
        // Linkage and the written storage class are separate properties in Clang.
        ASSERT_EQ(functions[3]->getStorageClass(), clang::SC_Extern);
        ASSERT_TRUE(functions[3]->isExternC());
        ASSERT_EQ(functions[5]->getStorageClass(), clang::SC_None);
        ASSERT_TRUE(functions[5]->isExternC());
        const std::vector<std::string> names{"::ordinary", "::internal", "::external", "::c_function", "::c_block", "::c_linkage_only"};
        const std::vector<ParserTypes::FunctionStorageClass> storage{
            ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED, ParserTypes::FUN_VAR_STORAGE_CLASS_STATIC,
            ParserTypes::FUN_VAR_STORAGE_CLASS_EXTERN,      ParserTypes::FUN_VAR_STORAGE_CLASS_EXTERN_C,
            ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED, ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(names[index]);
            expectProto(*serialize(functions[index]),
                        expectedFunction(names[index], "()", index, common(ParserTypes::FUNCTION_KIND_FREE, "void", storage[index])));
        }
    }

    TEST_F(FunctionDeclWrapperTest, DefinitionsPreserveBodiesAndConstantEvaluationKinds) {
        const auto functions = parse("int ordinary() { return 1; } constexpr int constant() { return 2; } consteval int immediate() { return 3; }");
        ASSERT_EQ(functions.size(), 3u);
        const std::vector<ParserTypes::ConstantEvaluationKind> kinds{
            ParserTypes::CONSTANT_EVALUATION_NONE, ParserTypes::CONSTANT_EVALUATION_CONSTEXPR, ParserTypes::CONSTANT_EVALUATION_CONSTEVAL};
        const std::vector<std::string> names{"::ordinary", "::constant", "::immediate"};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(names[index]);
            auto traits = common(ParserTypes::FUNCTION_KIND_FREE, "int", ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED, kinds[index]);
            *traits.mutable_inline_definition() = versioned<ParserTypes::VersionedString>("{\n    return " + std::to_string(index + 1) + ";\n}\n");
            expectProto(*serialize(functions[index]), expectedFunction(names[index], "()", index, traits));
        }
    }

    TEST_F(FunctionDeclWrapperTest, APrototypeDoesNotStealTheDefinitionsBodyAndDefaultsSurviveRedeclaration) {
        const auto functions = parse("int redeclared(int value = 4); int redeclared(int renamed) { return renamed + 1; }");
        ASSERT_EQ(functions.size(), 2u);
        const auto* prototype                = serialize(functions[0]);
        // Normal traversal defers this prototype; direct wrappers must also share its definition's identity.
        const auto* definition               = serialize(functions[1]);
        auto        declaration_traits       = common(ParserTypes::FUNCTION_KIND_FREE, "int");
        *declaration_traits.add_parameters() = parameter("value", "int", "4");
        expectProto(prototype->common(), declaration_traits);
        auto definition_traits                         = common(ParserTypes::FUNCTION_KIND_FREE, "int");
        *definition_traits.add_parameters()            = parameter("renamed", "int", "4");
        *definition_traits.mutable_inline_definition() = versioned<ParserTypes::VersionedString>("{\n    return renamed + 1;\n}\n");
        expectProto(definition->common(), definition_traits);
        expectId(prototype->metadata().decl_id(), functionId("::redeclared", "(int)"));
        expectId(definition->metadata().decl_id(), functionId("::redeclared", "(int)"));
        ParserTypes::TypeRef reference;
        UEMeta::DeclDb::queryDeclIdentity(functions[0], reference);
        ASSERT_TRUE(reference.has_decl_id());
        expectId(reference.decl_id(), functionId("::redeclared", "(int)"));
    }

    TEST_F(FunctionDeclWrapperTest, RenamedTemplateParametersShareIdentityAndPreserveOccurrences) {
        const auto functions = parse(R"cpp(
            template<typename B, typename T0>
            void fn(B a, T0 b);

            template<typename A, typename B>
            void fn(A a, B b);
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        ASSERT_NE(functions[0], functions[1]);
        ASSERT_EQ(functions[0]->getCanonicalDecl(), functions[1]->getCanonicalDecl());
        const auto* first  = serialize(functions[0]);
        const auto* second = serialize(functions[1]);
        const auto id = functionId("::fn", "(@0,@1)<typename,typename><> -> void");
        expectProto(first->metadata(), metadata("::fn", id, 0));
        expectProto(second->metadata(), metadata("::fn", id, 1));
        expectVersioned(first->common().parameters(0).type_ref().type_name(), "B");
        expectVersioned(second->common().parameters(0).type_ref().type_name(), "A");
        for (const auto* function : functions) {
            ParserTypes::TypeRef resolved;
            UEMeta::DeclDb::queryDeclIdentity(function, resolved);
            ASSERT_TRUE(resolved.has_decl_id());
            expectId(resolved.decl_id(), id);
        }
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(id), functions[0]);
    }

    TEST_F(FunctionDeclWrapperTest, IdentityIgnoresReturnTypeNamesDefaultsStorageAndBodiesButDistinguishesOverloadsAndScopes) {
        const auto first    = parse("namespace N { int stable(int value = 1); }");
        const auto changed  = parse("namespace N { static long stable(int renamed = 9) { return renamed; } }");
        const auto overload = parse("namespace N { int stable(long value); }");
        const auto other    = parse("namespace Other { int stable(int value); }");
        for (const auto* group : {&first, &changed, &overload, &other})
            ASSERT_EQ(group->size(), 1u);
        expectId(serialize(first[0])->metadata().decl_id(), functionId("::N::stable", "(int)"));
        UEMeta::DeclDb::reset(); // Compare independent source variants with the same identity.
        expectId(serialize(changed[0])->metadata().decl_id(), functionId("::N::stable", "(int)"));
        expectId(serialize(overload[0])->metadata().decl_id(), functionId("::N::stable", "(long)"));
        expectId(serialize(other[0])->metadata().decl_id(), functionId("::Other::stable", "(int)"));
        EXPECT_NE(functionId("::N::stable", "(int)"), functionId("::N::stable", "(long)"));
        EXPECT_NE(functionId("::N::stable", "(int)"), functionId("::Other::stable", "(int)"));
    }

    TEST_F(FunctionDeclWrapperTest, HashSpellingsAreRegisteredOnEntry) {
        const auto functions = parse("template<class Unused, class... Pack> requires (sizeof...(Pack) > 0) void check();");
        ASSERT_EQ(functions.size(), 1u);
        const auto* params = functions.front()->getDescribedFunctionTemplate()->getTemplateParameters();
        UEMeta::TemplateHashPrinter printer(functions.front());
        const auto& spellings = printer.getTemplateContext().getSpellings();
        const UEMeta::TemplateContext::Spellings expected{{params->getParam(0), "@0"}, {params->getParam(1), "@1"}};
        EXPECT_EQ(spellings, expected);

        std::string constraint;
        llvm::raw_string_ostream os{constraint};
        printer.printExpression(os, params->getRequiresClause());
        EXPECT_EQ(constraint, "(sizeof...(@1) > 0)");
        EXPECT_EQ(spellings, expected);
    }

    TEST_F(FunctionDeclWrapperTest, ArgumentBoundariesDistinguishOtherwiseIdenticalHashInputs) {
        const auto functions = parse(R"cpp(
            template<class T, class TT> void select(T, TT);
            template<class T, class TT> void select(TT, T);
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        const auto* first  = serialize(functions[0]);
        const auto* second = serialize(functions[1]);
        expectId(first->metadata().decl_id(), functionId("::select", "(@0,@1)<typename,typename><> -> void"));
        expectId(second->metadata().decl_id(), functionId("::select", "(@1,@0)<typename,typename><> -> void"));
        EXPECT_NE(UEMeta::Hash{first->metadata().decl_id()}, UEMeta::Hash{second->metadata().decl_id()});
    }

    TEST_F(FunctionDeclWrapperTest, HashesVariadicEllipsesSeparatelyFromTemplatePacks) {
        const auto functions = parse(R"cpp(
            void select();
            void select(...);
            void select(int);
            void select(int, ...);
            template<class... T> void select(T...);
            template<class... T> void select(T..., ...);
        )cpp");
        const std::vector<std::string_view> signatures{
            "()", "(...)", "(int)", "(int,...)", "(@0...)<typename...><> -> void", "(@0...,...)<typename...><> -> void"};
        ASSERT_EQ(functions.size(), signatures.size());
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(signatures[index]);
            expectId(serialize(functions[index])->metadata().decl_id(), functionId("::select", signatures[index]));
        }
    }

    TEST_F(FunctionDeclWrapperTest, SpecializationHashDistinguishesPacksAndPreservesEmptyLists) {
        const auto functions = parse(R"cpp(
            template<class... A, class... B> void choose(A..., B...);
            template<> void choose<int>(int, int, int) {}
            template<> void choose<int, int>(int, int, int) {}
            template<class... A> void empty();
            template<> void empty<>() {}
        )cpp", {"--target=x86_64-unknown-linux-gnu", "-pedantic-errors"});
        ASSERT_EQ(functions.size(), 5u);
        const UEMeta::Hash primary{serialize(functions[0])->metadata().decl_id()};
        const auto* first = serialize(functions[1]);
        const auto* second = serialize(functions[2]);
        EXPECT_NE(UEMeta::Hash{first->metadata().decl_id()}, UEMeta::Hash{second->metadata().decl_id()});
        expectId(first->common().template_details().primary_template_decl_id().decl_id(), primary);
        expectId(second->common().template_details().primary_template_decl_id().decl_id(), primary);

        const auto empty_primary = functionId("::empty", "()<typename...><> -> void");
        expectId(serialize(functions[3])->metadata().decl_id(), empty_primary);
        expectId(serialize(functions[4])->metadata().decl_id(), functionId("::empty", "()<><> -> void", empty_primary));
    }

    TEST_F(FunctionDeclWrapperTest, DependentArrayIdentityPreservesCvOnTheElementType) {
        const auto functions = parse(R"cpp(
            template<class T> void probe(T* const (&)[2]);
            template<class T> void probe(const T* (&)[2]);
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        expectId(serialize(functions[0])->metadata().decl_id(), functionId("::probe", "(@0 * const[2] &)<typename><> -> void"));
        expectId(serialize(functions[1])->metadata().decl_id(), functionId("::probe", "(const @0 *[2] &)<typename><> -> void"));
    }

    TEST_F(FunctionDeclWrapperTest, ParameterIdentityUsesCanonicalTypesAndIgnoresTopLevelCv) {
        const auto functions = parse(R"cpp(
            namespace N {
                struct Value {};
                using Alias = Value;
                void select(Alias*, const int);
                void select(Value* const, int) {}
                void select(const Value*, int);
            }
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        const UEMeta::Hash first{serialize(functions[0])->metadata().decl_id()};
        expectId(serialize(functions[1])->metadata().decl_id(), first);
        EXPECT_NE(UEMeta::Hash{serialize(functions[2])->metadata().decl_id()}, first);
    }

    TEST_F(FunctionDeclWrapperTest, FunctionParameterRenamesInDecltypeAndRequiresKeepIdentity) {
        const auto functions = parse(R"cpp(
            template<class T> auto select(T input) -> decltype(input) requires (sizeof(input) > 1);
            template<class T> auto select(T value) -> decltype(value) requires (sizeof(value) > 1) { return value; }
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        const UEMeta::Hash first{serialize(functions[0])->metadata().decl_id()};
        expectId(serialize(functions[1])->metadata().decl_id(), first);
    }

    TEST_F(FunctionDeclWrapperTest, CanonicalDecltypeKeepsItsIdentityWhenClangReusesAnotherFunctionsExpression) {
        const std::string function = "template<class T> auto get(const T& value) -> decltype(value.Num());";
        const auto alone = parse(function);
        ASSERT_EQ(alone.size(), 1u);
        const UEMeta::Hash id{serialize(alone.front())->metadata().decl_id()};

        UEMeta::DeclDb::reset();
        const auto with_earlier = parse("template<class T> auto earlier(const T& first) -> decltype(first.Num()); " + function);
        ASSERT_EQ(with_earlier.size(), 2u);
        expectId(serialize(with_earlier.back())->metadata().decl_id(), id);

        UEMeta::DeclDb::reset();
        const auto renamed = parse("template<class T> auto earlier(const T& other) -> decltype(other.Num()); " + function);
        ASSERT_EQ(renamed.size(), 2u);
        expectId(serialize(renamed.back())->metadata().decl_id(), id);
    }

    TEST_F(FunctionDeclWrapperTest, FixedTypeTemplateArgumentsIgnoreOuterParenthesesButPreserveGrouping) {
        const std::string prefix = R"cpp(
            template<bool, class R> struct EnableIf {};
            template<bool B, class R> using EnableIfT = typename EnableIf<B, R>::Type;
            template<class T> struct Trait { static constexpr bool Value = true; };
        )cpp";
        const auto plain = parse(prefix + "template<class T> EnableIfT<Trait<T>::Value, int> select(T);");
        ASSERT_EQ(plain.size(), 1u);
        const UEMeta::Hash id{serialize(plain.front())->metadata().decl_id()};

        UEMeta::DeclDb::reset();
        const auto parenthesized = parse(prefix + "template<class T> EnableIfT<((Trait<T>::Value)), int> select(T);");
        ASSERT_EQ(parenthesized.size(), 1u);
        expectId(serialize(parenthesized.front())->metadata().decl_id(), id);

        const auto grouped = parse(prefix + R"cpp(
            template<int N> EnableIfT<((N + 2) * 3 == 9), int> test();
            template<int N> EnableIfT<(N + 2 * 3 == 9), int> test();
            template<int... N> struct Values {};
            template<int N> void split(Values<(N, 1)>);
            template<int N> void split(Values<N, 1>);
        )cpp");
        ASSERT_EQ(grouped.size(), 4u);
        const UEMeta::Hash first{serialize(grouped[0])->metadata().decl_id()};
        EXPECT_NE(UEMeta::Hash{serialize(grouped[1])->metadata().decl_id()}, first);
        const UEMeta::Hash comma{serialize(grouped[2])->metadata().decl_id()};
        EXPECT_NE(UEMeta::Hash{serialize(grouped[3])->metadata().decl_id()}, comma);
    }

    TEST_F(FunctionDeclWrapperTest, DecltypeAndDeducedArgumentsKeepTypeChangingParentheses) {
        const auto functions = parse(R"cpp(
            template<decltype(auto) V> struct Value {};
            template<class T> void select(Value<T::Count>);
            template<class T> void select(Value<(T::Count)>);
            template<class T> auto read(T& item) -> decltype(item.Member);
            template<class T> auto read(T& item) -> decltype((item.Member));
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        const UEMeta::Hash value{serialize(functions[0])->metadata().decl_id()};
        EXPECT_NE(UEMeta::Hash{serialize(functions[1])->metadata().decl_id()}, value);
        const UEMeta::Hash member{serialize(functions[2])->metadata().decl_id()};
        EXPECT_NE(UEMeta::Hash{serialize(functions[3])->metadata().decl_id()}, member);
    }

    TEST_F(FunctionDeclWrapperTest, NonTypeParameterAliasesAndFunctionPackNamesKeepIdentity) {
        const auto functions = parse(R"cpp(
            using Index = int;
            template<Index... N> void select();
            template<int... N> void select() {}
            template<class... T> void count(T... input) requires (sizeof...(input) > 0);
            template<class... T> void count(T... value) requires (sizeof...(value) > 0) {}
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        const UEMeta::Hash select_id{serialize(functions[0])->metadata().decl_id()};
        expectId(serialize(functions[1])->metadata().decl_id(), select_id);
        const UEMeta::Hash count_id{serialize(functions[2])->metadata().decl_id()};
        expectId(serialize(functions[3])->metadata().decl_id(), count_id);
    }

    TEST_F(FunctionDeclWrapperTest, ClangEnableIfPredicatesDistinguishOverloads) {
        const auto functions = parse(R"cpp(
            int select(int input) __attribute__((enable_if(input == 1, "one")));
            int select(int input) __attribute__((enable_if(input == 2, "two")));
            int select(int value) __attribute__((enable_if(value == 1, "first"))) { return 1; }
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        const UEMeta::Hash first{serialize(functions[0])->metadata().decl_id()};
        EXPECT_NE(UEMeta::Hash{serialize(functions[1])->metadata().decl_id()}, first);
        expectId(serialize(functions[2])->metadata().decl_id(), first);
    }

    TEST_F(FunctionDeclWrapperTest, RenamingANonTypeParameterPreservesQualifiedTypeArguments) {
        const auto functions = parse(R"cpp(
            struct Count {};
            template<class, int> struct Buffer {};
            template<int Count> void select(Buffer<::Count, Count>);
            template<int Length> void select(Buffer<::Count, Length>);
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        const auto* first = serialize(functions[0]);
        const auto* second = serialize(functions[1]);
        expectId(second->metadata().decl_id(), UEMeta::Hash{first->metadata().decl_id()});
    }

    TEST_F(FunctionDeclWrapperTest, UnnamedAndAdjustedParametersPreserveOrderAndQualifiers) {
        const auto functions = parse("void adjusted(int values[3], int callback(double), const int&, int = 1 + 2);");
        ASSERT_EQ(functions.size(), 1u);
        auto traits              = common();
        *traits.add_parameters() = parameter("values", "int *");
        *traits.add_parameters() = parameter("callback", "int (*)(double)");
        // A function type has no single declaration identity and is not a builtin type.
        traits.mutable_parameters(1)->mutable_type_ref()->set_is_unknown(true);
        *traits.add_parameters() = parameter("", "const int &");
        *traits.add_parameters() = parameter("", "int", "1 + 2");
        expectProto(serialize(functions[0])->common(), traits);
    }

    TEST_F(FunctionDeclWrapperTest, TypeReferencesKeepAliasSpellingAndResolveRegisteredDeclarations) {
        const auto functions = parse("namespace N { struct Node {}; using Alias = Node; const Alias* link(Node& value); }");
        ASSERT_EQ(functions.size(), 1u);
        auto* record = functions[0]->getParamDecl(0)->getType()->getPointeeType()->getAsTagDecl();
        ASSERT_NE(record, nullptr);
        const auto type_id = variableId("known-node-type");
        UEMeta::DeclDb::addDeclIdentity(record, type_id);
        auto traits              = common(ParserTypes::FUNCTION_KIND_FREE, "const ::N::Alias *");
        *traits.add_parameters() = parameter("value", "::N::Node &");
        auto expected_type = builtin("const ::N::Alias *");
        type_id.putProtoHash(expected_type.mutable_decl_id());
        *traits.mutable_return_type() = versionedRef(expected_type);
        type_id.putProtoHash(traits.mutable_parameters(0)->mutable_type_ref()->mutable_decl_id());
        expectProto(serialize(functions[0])->common(), traits);
    }

    TEST_F(FunctionDeclWrapperTest, UnresolvedTagsAreNotMarkedAsBuiltins) {
        const auto functions = parse("struct Unknown; Unknown* unresolved(Unknown& input);");
        ASSERT_EQ(functions.size(), 1u);
        auto traits = common(ParserTypes::FUNCTION_KIND_FREE, "::Unknown *");
        traits.mutable_return_type()->clear_is_builtin_or_template();
        *traits.mutable_return_type()->mutable_is_unknown() = boolean(true);
        *traits.add_parameters() = parameter("input", "::Unknown &");
        traits.mutable_parameters(0)->mutable_type_ref()->set_is_unknown(true);
        expectProto(serialize(functions[0])->common(), traits);
    }

    TEST_F(FunctionDeclWrapperTest, FriendDefinitionIsAFreeFunctionInItsNamespace) {
        const auto functions = parse("namespace N { struct Owner { friend int friend_function(int x) { return x; } }; }");
        ASSERT_EQ(functions.size(), 1u);
        auto traits                         = common(ParserTypes::FUNCTION_KIND_FREE, "int");
        *traits.mutable_is_friend()         = boolean(true);
        *traits.add_parameters()            = parameter("x", "int");
        *traits.mutable_inline_definition() = versioned<ParserTypes::VersionedString>("{\n    return x;\n}\n");
        expectProto(*serialize(functions[0]), expectedFunction("::N::friend_function", "(int)", 0, traits));
    }

    TEST_F(FunctionDeclWrapperTest, DependentHiddenFriendPrototypesDoNotClaimNamespaceIdentities) {
        const auto functions = parse(R"cpp(
            template<class T> struct First {
                template<class U> friend U make(U);
                friend int hidden(First) { return 1; }
            };
            template<class T> struct Second {
                template<class U> friend U make(U);
            };
            template<class U> U make(U value) { return value; }
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        for (const auto* candidate : {functions[0], functions[2]}) {
            ASSERT_EQ(candidate->getFriendObjectKind(), clang::Decl::FOK_Undeclared);
            ASSERT_EQ(candidate->getDefinition(), nullptr);
        }
        for (auto* function : functions)
            UEMeta::DeclDb::serializeIfNeeded(function);

        expectUnregistered(functions[0]);
        expectUnregistered(functions[2]);
        ParserTypes::TypeRef ref;
        UEMeta::DeclDb::queryDeclIdentity(functions[1], ref);
        EXPECT_TRUE(ref.has_decl_id());
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(functionId("::make", "(@0)<typename><> -> @0")), functions[3]);
    }

    TEST_F(FunctionDeclWrapperTest, DeletedFreeFunctionsAndDefaultedFriendComparisonsRetainDefinitionKind) {
        const auto functions = parse("void removed(int) = delete; struct Equal { friend bool operator==(const Equal&, const Equal&) = default; };");
        ASSERT_EQ(functions.size(), 2u);
        auto deleted = common();
        *deleted.mutable_definition_kind() = versioned<ParserTypes::VersionedFunctionDefinitionKind>(ParserTypes::FUNCTION_DEFINITION_DELETED);
        *deleted.add_parameters() = parameter("", "int");
        expectProto(serialize(functions[0])->common(), deleted);
        const auto* comparison = serialize(functions[1]);
        expectMetadata(comparison->metadata(), "::operator==");
        auto traits = common(ParserTypes::FUNCTION_KIND_FREE, "bool", ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED,
                             ParserTypes::CONSTANT_EVALUATION_CONSTEXPR);
        *traits.mutable_definition_kind() = versioned<ParserTypes::VersionedFunctionDefinitionKind>(ParserTypes::FUNCTION_DEFINITION_DEFAULTED);
        *traits.mutable_is_friend() = boolean(true);
        for (int index = 0; index < 2; ++index) {
            auto* argument = traits.add_parameters();
            *argument      = parameter("", "const ::Equal &");
            argument->mutable_type_ref()->set_is_unknown(true);
        }
        expectProto(comparison->common(), traits);
    }

    TEST_F(FunctionDeclWrapperTest, PendingDefaultsAndLateParsedBodiesRemainAbsent) {
        const auto functions = parse("void pending(int value = 7); template<class T> void delayed(T value);");
        ASSERT_EQ(functions.size(), 2u);
        functions[0]->getParamDecl(0)->setUnparsedDefaultArg();
        auto traits              = common();
        *traits.add_parameters() = parameter("value", "int");
        expectProto(serialize(functions[0])->common(), traits);
        functions[1]->setLateTemplateParsed(true);
        ASSERT_TRUE(functions[1]->doesThisDeclarationHaveABody());
        EXPECT_FALSE(serialize(functions[1])->common().has_inline_definition());
    }

    TEST_F(FunctionDeclWrapperTest, SynthesizedNonIdentifierParameterNamesUseTheirPrintedSpelling) {
        const auto functions = parse("void synthesized(int value);");
        ASSERT_EQ(functions.size(), 1u);
        // Parsed C++ parameters are identifiers. Use Clang's public mutation API to test
        // the fallback for a synthesized/recovery declaration with another name kind.
        auto& context = functions[0]->getASTContext();
        functions[0]->getParamDecl(0)->setDeclName(context.DeclarationNames.getCXXOperatorName(clang::OO_Plus));
        auto traits              = common();
        *traits.add_parameters() = parameter("operator+", "int");
        const auto* message      = serialize(functions[0]);
        expectProto(message->common(), traits);
        expectId(message->metadata().decl_id(), functionId("::synthesized", "(int)"));
    }

    TEST_F(FunctionDeclWrapperTest, PrimaryTemplatePreservesParametersDefaultsAndDependentFunctionTypes) {
        const auto functions = parse("template<class T, int N = 3> T select(T value);");
        ASSERT_EQ(functions.size(), 1u);
        auto traits                        = common(ParserTypes::FUNCTION_KIND_FREE, "T");
        *traits.add_parameters()           = parameter("value", "T");
        *traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
            parameters {
                kind: TEMPLATE_PARAMETER_KIND_CLASS
                type { type_name { versions { source_versions: "test-version" value: "T" } } is_builtin_or_template: true }
            }
            parameters {
                kind: TEMPLATE_PARAMETER_KIND_NON_TYPE
                name { versions { source_versions: "test-version" value: "N" } }
                type { type_name { versions { source_versions: "test-version" value: "int" } } is_builtin_or_template: true }
                value { versions { source_versions: "test-version" value: "3" } }
            }
        )pb");
        const auto* message                = serialize(functions[0]);
        expectProto(message->common(), traits);
        expectId(message->metadata().decl_id(), functionId("::select", "(@0)<typename,int><> -> @0"));
    }

    TEST_F(FunctionDeclWrapperTest, DependentReturnTypesDistinguishOverloadsAndNormalizeRedeclarations) {
        const std::string types = R"cpp(
            template<class T, class U> constexpr bool Matches = sizeof(T) == sizeof(U);
            template<bool, class R> struct EnableIf {};
            template<class R> struct EnableIf<true, R> { using Type = R; };
            template<bool Condition, class R> using EnableIfT = typename EnableIf<Condition, R>::Type;
        )cpp";
        const auto functions = parse(types + R"cpp(
            template<class T, class U>
            EnableIfT<Matches<typename T::Integer, U>, bool> select(T&, U&);
            template<class T, class U>
            EnableIfT<Matches<typename T::Real, U>, bool> select(T&, U&);
            template<class Value, class Other>
            typename EnableIf<Matches<typename Value::Integer, Other>, bool>::Type select(Value&, Other&);
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        ASSERT_EQ(functions[0]->getCanonicalDecl(), functions[2]->getCanonicalDecl());
        const UEMeta::Hash first{serialize(functions[0])->metadata().decl_id()};
        const UEMeta::Hash second{serialize(functions[1])->metadata().decl_id()};
        EXPECT_NE(first, second);
        expectId(serialize(functions[2])->metadata().decl_id(), first);
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(first), functions[0]);
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(second), functions[1]);

        UEMeta::DeclDb::reset();
        const auto renamed = parse(types + R"cpp(
            template<class Value, class Other>
            typename EnableIf<Matches<typename Value::Integer, Other>, bool>::Type select(Value&, Other&);
        )cpp");
        ASSERT_EQ(renamed.size(), 1u);
        expectId(serialize(renamed[0])->metadata().decl_id(), first);
    }

    TEST_F(FunctionDeclWrapperTest, ConcreteReturnTypesDistinguishTemplatesAndTheirSpecializations) {
        const auto functions = parse(R"cpp(
            using Result = long;
            template<class T> Result select(T);
            template<class T> bool select(T);
            template<> long select<int>(int);
            template<> bool select<int>(int);
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        const auto long_id = functionId("::select", "(@0)<typename><> -> long");
        const auto bool_id = functionId("::select", "(@0)<typename><> -> bool");
        expectId(serialize(functions[0])->metadata().decl_id(), long_id);
        expectId(serialize(functions[1])->metadata().decl_id(), bool_id);
        const auto* long_specialization = serialize(functions[2]);
        const auto* bool_specialization = serialize(functions[3]);
        expectId(long_specialization->metadata().decl_id(), functionId("::select", "(int)<><int> -> long", long_id));
        expectId(bool_specialization->metadata().decl_id(), functionId("::select", "(int)<><int> -> bool", bool_id));
        expectId(long_specialization->common().template_details().primary_template_decl_id().decl_id(), long_id);
        expectId(bool_specialization->common().template_details().primary_template_decl_id().decl_id(), bool_id);
    }

    TEST_F(FunctionDeclWrapperTest, ConceptConstraintsDistinguishOverloadsAndLeaveUnconstrainedParametersAbsent) {
        const auto functions = parse(R"cpp(
            template<class T> concept Small = sizeof(T) <= 4;
            template<class T> concept Large = sizeof(T) > 4;
            template<Small T> void choose(T);
            template<Large T> void choose(T);
            template<class T> void choose(T);
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        const auto* small = serialize(functions[0]);
        const auto* large = serialize(functions[1]);
        const auto* plain = serialize(functions[2]);
        EXPECT_EQ(small->common().template_details().parameters(0).constraint(), "Small");
        EXPECT_EQ(large->common().template_details().parameters(0).constraint(), "Large");
        EXPECT_FALSE(plain->common().template_details().parameters(0).has_constraint());
        EXPECT_FALSE(small->common().template_details().has_requirement());
        EXPECT_NE(small->metadata().decl_id().SerializeAsString(), large->metadata().decl_id().SerializeAsString());
        EXPECT_NE(small->metadata().decl_id().SerializeAsString(), plain->metadata().decl_id().SerializeAsString());
        expectId(plain->metadata().decl_id(), functionId("::choose", "(@0)<typename><> -> void"));
    }

    TEST_F(FunctionDeclWrapperTest, ConceptConstraintsPreserveArgumentsPacksNestedParametersAndConstrainedAuto) {
        const auto functions = parse(R"cpp(
            namespace N {
                template<class T> concept Any = true;
                template<class T, class U> concept Fits = sizeof(T) <= sizeof(U);
            }
            template<template<N::Fits<int> U> class Container, N::Any auto Value, N::Any... Ts> void nested();
            void abbreviated(N::Fits<int> auto value);
            template<N::Any<> auto Value> void explicit_arguments();
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        const auto& details = serialize(functions[0])->common().template_details();
        ASSERT_EQ(details.parameters_size(), 3);
        ASSERT_EQ(details.parameters(0).parameters_size(), 1);
        EXPECT_FALSE(details.parameters(0).has_constraint());
        EXPECT_EQ(details.parameters(0).parameters(0).constraint(), "N::Fits<int>");
        EXPECT_EQ(details.parameters(1).constraint(), "N::Any");
        EXPECT_EQ(details.parameters(2).constraint(), "N::Any");
        EXPECT_TRUE(details.parameters(2).is_parameter_pack());
        const auto& abbreviated = serialize(functions[1])->common().template_details();
        ASSERT_EQ(abbreviated.parameters_size(), 1);
        EXPECT_EQ(abbreviated.parameters(0).constraint(), "N::Fits<int>");
        EXPECT_EQ(serialize(functions[2])->common().template_details().parameters(0).constraint(), "N::Any<>");
    }

    TEST_F(FunctionDeclWrapperTest, ConceptIdentityUsesResolvedNameAndCanonicalTypeArguments) {
        const std::string concepts = R"cpp(
            namespace First { template<class T, class U> concept Fit = sizeof(T) == sizeof(U); }
            namespace Second { template<class T, class U> concept Fit = sizeof(T) > sizeof(U); }
            using Index = int;
        )cpp";
        const auto imported = parse(concepts + "using First::Fit; template<Fit<Index> T> void select(T);");
        const auto qualified = parse(concepts + "template<::First::Fit<int> T> void select(T);");
        const auto different = parse(concepts + "using Second::Fit; template<Fit<Index> T> void select(T);");
        ASSERT_EQ(imported.size(), 1u);
        ASSERT_EQ(qualified.size(), 1u);
        ASSERT_EQ(different.size(), 1u);

        const UEMeta::Hash first{serialize(imported[0])->metadata().decl_id()};
        UEMeta::DeclDb::reset();
        expectId(serialize(qualified[0])->metadata().decl_id(), first);
        UEMeta::DeclDb::reset();
        EXPECT_NE(UEMeta::Hash{serialize(different[0])->metadata().decl_id()}, first);
    }

    TEST_F(FunctionDeclWrapperTest, RequiresClausesPreserveHeadTrailingAndCombinedExpressionsAndDistinguishOverloads) {
        const auto functions = parse(R"cpp(
            template<class T> concept Small = sizeof(T) <= 4;
            template<class T> concept Large = sizeof(T) > 4;
            template<class T> requires Small<T> void choose(T);
            template<class T> requires Large<T> void choose(T);
            template<class T> void trailing(T) requires Small<T>;
            template<class T> requires Small<T> || Large<T> void both(T) requires Large<T>;
            template<class T> void expression(T) requires requires(T value) { value + value; };
        )cpp");
        ASSERT_EQ(functions.size(), 5u);
        const auto* small = serialize(functions[0]);
        const auto* large = serialize(functions[1]);
        EXPECT_EQ(small->common().template_details().requirement(), "Small<T>");
        EXPECT_EQ(large->common().template_details().requirement(), "Large<T>");
        EXPECT_NE(small->metadata().decl_id().SerializeAsString(), large->metadata().decl_id().SerializeAsString());
        EXPECT_EQ(serialize(functions[2])->common().template_details().requirement(), "Small<T>");
        EXPECT_EQ(serialize(functions[3])->common().template_details().requirement(), "(Small<T> || Large<T>) && (Large<T>)");
        const auto& expression = serialize(functions[4])->common().template_details().requirement();
        EXPECT_NE(expression.find("requires (T value)"), std::string::npos);
        EXPECT_NE(expression.find("value + value;"), std::string::npos);
    }

    TEST_F(FunctionDeclWrapperTest, RequiresExpressionParametersUseTheirPositionsInTheHash) {
        const auto identity = [this](std::string_view source) {
            UEMeta::DeclDb::reset();
            const auto functions = parse(source);
            if (functions.size() != 1u) {
                ADD_FAILURE() << "Expected a single function";
                return UEMeta::Hash{};
            }
            return UEMeta::Hash{serialize(functions.front())->metadata().decl_id()};
        };
        const auto original = identity(R"cpp(
            template<class T> concept Result = true;
            template<class T, class... Ts> void select(T, Ts...)
                requires requires(T value, Ts... inputs) {
                    typename T::Type;
                    { value.read() } noexcept -> Result;
                    requires (sizeof...(inputs) > 0);
                };
        )cpp");
        EXPECT_EQ(identity(R"cpp(
            template<class T> concept Result = true;
            template<class U, class... Us> void select(U, Us...)
                requires requires(U item, Us... rest) {
                    typename U::Type;
                    { item.read() } noexcept -> Result;
                    requires (sizeof...(rest) > 0);
                };
        )cpp"), original);
        EXPECT_NE(identity(R"cpp(
            template<class T> concept Result = true;
            template<class T, class... Ts> void select(T, Ts...)
                requires requires(T value, Ts... inputs) {
                    typename T::Type;
                    { value.read() } -> Result;
                    requires (sizeof...(inputs) > 0);
                };
        )cpp"), original);
    }

    TEST_F(FunctionDeclWrapperTest, ExplicitSpecializationReferencesItsPrimaryAndIncludesConcreteArgumentsInIdentity) {
        const auto functions = parse("template<class T, int N> T select(T value); template<> int select<int, 2>(int value);");
        ASSERT_EQ(functions.size(), 2u);
        const auto primary_id = functionId("::select", "(@0)<typename,int><> -> @0");
        expectId(serialize(functions[0])->metadata().decl_id(), primary_id);
        auto traits                        = common(ParserTypes::FUNCTION_KIND_FREE, "int");
        *traits.add_parameters()           = parameter("value", "int");
        *traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
            specialization_kind: TEMPLATE_SPECIALIZATION_EXPLICIT
            primary_template_decl_id { type_name { versions { source_versions: "test-version" value: "select" } } }
            specialized_parameters {
                kind: TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE
                type { type_name { versions { source_versions: "test-version" value: "int" } } is_builtin_or_template: true }
            }
            specialized_parameters {
                kind: TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_VALUE
                value { versions { source_versions: "test-version" value: "2" } }
            }
        )pb");
        primary_id.putProtoHash(traits.mutable_template_details()->mutable_primary_template_decl_id()->mutable_decl_id());
        const auto* message = serialize(functions[1]);
        expectProto(message->common(), traits);
        expectId(message->metadata().decl_id(), functionId("::select", "(int)<><int,2> -> int", primary_id));
    }

    TEST_F(FunctionDeclWrapperTest, SpecializationWithoutRegisteredPrimaryDoesNotInventAReference) {
        const auto functions = parse("template<class T> void select(T); template<> void select<int>(int);");
        ASSERT_EQ(functions.size(), 2u);
        auto traits                        = common();
        *traits.add_parameters()           = parameter("", "int");
        *traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
            specialization_kind: TEMPLATE_SPECIALIZATION_EXPLICIT
            specialized_parameters {
                kind: TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE
                type { type_name { versions { source_versions: "test-version" value: "int" } } is_builtin_or_template: true }
            }
        )pb");
        const auto* early = serialize(functions[1]);
        expectProto(early->common(), traits);
        expectUnregistered(functions[0]);

        const UEMeta::Hash primary_id{serialize(functions[0])->metadata().decl_id()};
        const auto* late = serialize(functions[1]);
        expectId(early->metadata().decl_id(), functionId("::select", "(int)<><int> -> void", primary_id));
        expectId(late->metadata().decl_id(), UEMeta::Hash{early->metadata().decl_id()});
        expectId(late->common().template_details().primary_template_decl_id().decl_id(), primary_id);
    }

    TEST_F(FunctionDeclWrapperTest, SpecializationsOfConstrainedOverloadsHashTheirOwnPrimary) {
        const auto functions = parse(R"cpp(
            template<class T> int select(T) { return 0; }
            template<> int select<int>(int) { return 1; }

            template<class T> requires (sizeof(T) > 0)
            int select(T) { return 2; }
            template<> int select<int>(int) { return 3; }
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 4u);
        const UEMeta::Hash first_primary{serialize(functions[0])->metadata().decl_id()};
        const UEMeta::Hash first_specialization{serialize(functions[1])->metadata().decl_id()};
        const UEMeta::Hash second_primary{serialize(functions[2])->metadata().decl_id()};
        const UEMeta::Hash second_specialization{serialize(functions[3])->metadata().decl_id()};
        EXPECT_EQ(first_specialization, functionId("::select", "(int)<><int> -> int", first_primary));
        EXPECT_EQ(second_specialization, functionId("::select", "(int)<><int> -> int", second_primary));
        EXPECT_NE(first_specialization, second_specialization);
    }

    TEST_F(FunctionDeclWrapperTest, MethodsThroughBaseFunctionPointersKeepTheirKindsQualifiersAndRecordOwnership) {
        const auto functions = parse(R"cpp(struct Owner {
            Owner(); ~Owner(); explicit operator bool() const; static void create();
            void cv() const volatile &; void move() &&; template<class T> void choose(T);
        }; template<> void Owner::choose<int>(int);)cpp");
        ASSERT_EQ(functions.size(), 8u);
        const std::vector<std::string> names{"Owner", "~Owner", "operator bool", "create", "cv", "move", "choose", "choose"};
        const std::vector<std::string> signatures{
            "()", "()", "() const", "()", "() const volatile &", "() &&", "(@0)<typename><> -> void", "(int)<><int> -> void"};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            auto traits = common(ParserTypes::FUNCTION_KIND_MEMBER);
            *traits.mutable_definition_kind() = versioned<ParserTypes::VersionedFunctionDefinitionKind>(ParserTypes::FUNCTION_DEFINITION_NORMAL);
            if (index < 2) {
                traits.set_kind(index == 0 ? ParserTypes::FUNCTION_KIND_CONSTRUCTOR : ParserTypes::FUNCTION_KIND_DESTRUCTOR);
                traits.clear_return_type();
                if (index == 0)
                    *traits.mutable_is_explicit() = boolean(false);
            }
            else if (index == 2) {
                traits.set_kind(ParserTypes::FUNCTION_KIND_MEMBER_CONVERSION);
                *traits.mutable_return_type() = versionedRef(builtin("bool"));
                *traits.mutable_is_explicit()                                       = boolean(true);
            }
            else if (index == 3) {
                traits.set_kind(ParserTypes::FUNCTION_KIND_STATIC_MEMBER);
                *traits.mutable_storage_class() = versioned<ParserTypes::VersionedFunctionStorageClass>(ParserTypes::FUN_VAR_STORAGE_CLASS_STATIC);
            }
            else if (index == 6) {
                *traits.add_parameters()           = parameter("", "T");
                *traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
                    parameters {
                        kind: TEMPLATE_PARAMETER_KIND_CLASS
                        type { type_name { versions { source_versions: "test-version" value: "T" } } is_builtin_or_template: true }
                    }
                )pb");
            }
            else if (index == 7) {
                *traits.add_parameters()           = parameter("", "int");
                *traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
                    specialization_kind: TEMPLATE_SPECIALIZATION_EXPLICIT
                    specialized_parameters {
                        kind: TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE
                        type { type_name { versions { source_versions: "test-version" value: "int" } } is_builtin_or_template: true }
                    }
                )pb");
            }
            // serialize accepts FunctionDecl*, so this exercises the base-pointer instantiation, not MethodDeclWrapper.
            auto expected = expectedFunction("::Owner::" + names[index], signatures[index], index, traits);
            if (index == 7) {
                const auto primary_id = functionId("::Owner::choose", signatures[6]);
                functionId("::Owner::choose", signatures[7], primary_id).putProtoHash(expected.mutable_metadata()->mutable_decl_id());
            }
            expectProto(*serialize(functions[index]), expected);
            expectUnregistered(functions[index]);
        }
    }

    TEST_F(FunctionDeclWrapperTest, ImplicitAndExplicitInstantiationsPreserveKindArgumentsPrimaryAndAvailableBodies) {
        const auto functions = parse(R"cpp(
            template<class T> T twice(T value) { return value + value; }
            template int twice<int>(int);
            extern template long twice<long>(long);
            double used = twice(1.0);
        )cpp");
        ASSERT_FALSE(functions.empty());
        auto* primary = functions[0]->getDescribedFunctionTemplate();
        ASSERT_NE(primary, nullptr);
        const auto primary_id = functionId("::twice", "(@0)<typename><> -> @0");
        expectId(serialize(functions[0])->metadata().decl_id(), primary_id);
        int count = 0;
        for (auto* specialization : primary->specializations()) {
            const auto kind             = specialization->getTemplateSpecializationKind();
            const auto implicit         = kind == clang::TSK_ImplicitInstantiation;
            const auto declaration_only = kind == clang::TSK_ExplicitInstantiationDeclaration;
            ASSERT_TRUE(implicit || declaration_only || kind == clang::TSK_ExplicitInstantiationDefinition);
            const std::string type = implicit ? "double" : declaration_only ? "long" : "int";
            SCOPED_TRACE(type);
            auto traits              = common(ParserTypes::FUNCTION_KIND_FREE, type);
            *traits.add_parameters() = parameter("value", type);
            if (!declaration_only)
                *traits.mutable_inline_definition() = versioned<ParserTypes::VersionedString>("{\n    return value + value;\n}\n");
            auto* details = traits.mutable_template_details();
            details->set_specialization_kind(implicit           ? ParserTypes::TEMPLATE_SPECIALIZATION_IMPLICIT
                                             : declaration_only ? ParserTypes::TEMPLATE_SPECIALIZATION_EXPLICIT_INSTANTIATION_DECLARATION
                                                                : ParserTypes::TEMPLATE_SPECIALIZATION_EXPLICIT_INSTANTIATION_DEFINITION);
            *details->mutable_primary_template_decl_id()->mutable_type_name() = versioned<ParserTypes::VersionedString>("twice");
            primary_id.putProtoHash(details->mutable_primary_template_decl_id()->mutable_decl_id());
            auto* argument = details->add_specialized_parameters();
            argument->set_kind(ParserTypes::TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE);
            *argument->mutable_type() = builtin(type);
            const auto* message       = serialize(specialization);
            expectProto(message->common(), traits);
            expectId(message->metadata().decl_id(), functionId("::twice", "(" + type + ")<><" + type + "> -> " + type, primary_id));
            ++count;
        }
        EXPECT_EQ(count, 3);
    }

    TEST_F(FunctionDeclWrapperTest, ForwardTypeReferencesRetainTheirOccurrenceInReturnAndParameterTypes) {
        const auto functions = parse("struct Node {}; Node* forward(Node& input);");
        ASSERT_EQ(functions.size(), 1u);
        auto* record = functions[0]->getReturnType()->getPointeeType()->getAsTagDecl()->getDefinition();
        ASSERT_NE(record, nullptr);
        UEMeta::DeclDb::addForwardDeclaration(record);
        ParserTypes::TypeRef reference;
        UEMeta::DeclDb::queryDeclIdentity(record, reference);
        ASSERT_TRUE(reference.has_forward_decl_index());
        EXPECT_EQ(reference.forward_decl_index(), 0u);
        auto traits              = common(ParserTypes::FUNCTION_KIND_FREE, "::Node *");
        *traits.add_parameters() = parameter("input", "::Node &");
        traits.mutable_return_type()->clear_is_builtin_or_template();
        *traits.mutable_return_type()->mutable_forward_decl_index() = versioned<ParserTypes::VersionedUint64>(0);
        traits.mutable_parameters(0)->mutable_type_ref()->set_forward_decl_index(0);
        expectProto(*serialize(functions[0]), expectedFunction("::forward", "(Node &)", 1, traits));
    }

    TEST_F(FunctionDeclWrapperTest, StaticAndMemberToFileWriteOnlyFunctionFilesWithoutReadingThemBack) {
        const auto functions = parse("void written(); void member_written();");
        ASSERT_EQ(functions.size(), 2u);
        const auto* message = serialize(functions[0]);
        const auto  path    = outputPath(message->metadata(), "function.bin");
        ASSERT_FALSE(std::filesystem::exists(path));
        FunctionDeclWrapper<>::toFile(message, arena);
        expectOutput(path);
        const auto before = outputFiles();
        FunctionDeclWrapper{functions[1], arena}.toFile();
        const auto                         after = outputFiles();
        std::vector<std::filesystem::path> added;
        std::set_difference(after.begin(), after.end(), before.begin(), before.end(), std::back_inserter(added));
        ASSERT_EQ(added.size(), 1u);
        EXPECT_EQ(added[0].extension(), ".bin");
        EXPECT_EQ(added[0].stem().extension(), ".function");
        expectOutput(added[0]);
    }

    TEST_F(FunctionDeclWrapperTest, ToFileRejectsMissingInputsAndPropagatesOpenFailures) {
        EXPECT_THROW(FunctionDeclWrapper<>::toFile(nullptr, arena), std::invalid_argument);
        const auto functions = parse("void cannot_write();");
        ASSERT_EQ(functions.size(), 1u);
        const auto* message = serialize(functions[0]);
        EXPECT_THROW(FunctionDeclWrapper<>::toFile(message, nullptr), std::invalid_argument);
        const auto path = outputPath(message->metadata(), "function.bin");
        ASSERT_TRUE(std::filesystem::create_directory(path));
        EXPECT_THROW(FunctionDeclWrapper<>::toFile(message, arena), std::runtime_error);
        EXPECT_TRUE(std::filesystem::remove(path));
    }
} // namespace
