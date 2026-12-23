#include <fstream>

#include "CallableTest.hpp"
#include "UEMeta/clang/MangleDb.hpp"
#include "UEMeta/clang/wrappers/FunctionDeclWrapper.hpp"
#include "clang/Basic/TargetInfo.h"
#include "llvm/ADT/ScopeExit.h"

namespace {
    using namespace UEMeta::Testing;
    using UEMeta::MethodDeclWrapper;

    class MethodDeclWrapperTest : public CallableTest {
    protected:
        ParserTypes::MemberFunction* serialize(clang::FunctionDecl* declaration, bool known_layout = false) const {
            auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(declaration);
            if (!method) {
                ADD_FAILURE() << "Expected a method";
                return nullptr;
            }
            const UEMeta::TemplateHashPrinter owner(method->getParent());
            return MethodDeclWrapper{method, arena, owner.getTemplateContext()}.serialize(known_layout, {});
        }

        static ParserTypes::MemberFunction expectedMethod(std::string_view name, const UEMeta::Hash& identity, ParserTypes::FunctionCommon traits,
                                                          ParserTypes::AccessSpecifier access = ParserTypes::ACCESS_SPECIFIER_PUBLIC,
                                                          bool is_const = false, bool is_volatile = false, bool is_deleted = false,
                                                          ParserTypes::FunctionVirtuality virtuality = ParserTypes::FUNCTION_VIRTUALITY_NONE) {
            ParserTypes::MemberFunction message;
            message.set_name(name);
            message.mutable_func_id()->set_a(identity.a);
            message.mutable_func_id()->set_b(identity.b);
            *message.mutable_common()      = std::move(traits);
            *message.mutable_access()      = versioned<ParserTypes::VersionedAccessSpecifier>(access);
            *message.mutable_is_const()    = boolean(is_const);
            *message.mutable_is_volatile() = boolean(is_volatile);
            *message.mutable_is_deleted()  = boolean(is_deleted);
            *message.mutable_virtuality()  = versioned<ParserTypes::VersionedFunctionVirtualityKind>(virtuality);
            return message;
        }

        static ParserTypes::FunctionCommon methodCommon(ParserTypes::FunctionKind         kind = ParserTypes::FUNCTION_KIND_MEMBER,
                                                        std::optional<std::string_view>   return_type = "void",
                                                        ParserTypes::FunctionStorageClass storage = ParserTypes::FUN_VAR_STORAGE_CLASS_UNSPECIFIED) {
            auto traits = common(kind, return_type, storage);
            *traits.mutable_definition_kind() = versioned<ParserTypes::VersionedFunctionDefinitionKind>(ParserTypes::FUNCTION_DEFINITION_NORMAL);
            return traits;
        }

        static void simpleLocation(ParserTypes::MemberFunction& expected, uint64_t index) {
            auto* dispatch = expected.mutable_virtual_dispatch()->mutable_simple();
            *dispatch->mutable_vtable_index() = versioned<ParserTypes::VersionedUint64>(index);
        }

        static void multipleLocation(ParserTypes::MemberFunction& expected, uint64_t index, int64_t offset) {
            auto* dispatch = expected.mutable_virtual_dispatch()->mutable_multiple();
            *dispatch->mutable_vtable_index()  = versioned<ParserTypes::VersionedUint64>(index);
            *dispatch->mutable_vtable_offset() = versioned<ParserTypes::VersionedInt64>(offset);
        }

        static bool serializeAndReadMangledTargets(ParserTypes::MangledNames& targets) {
            UEMeta::MangleDb::serializeMangledNames();
            const auto path = UEMeta::Config::getConfig().getOutputDirectory().getUnderlyingPath() / "mangled.targets.bin";
            std::ifstream input(path, std::ios::binary);
            return targets.ParseFromIstream(&input);
        }

        static std::vector<const ParserTypes::MangledNames::MangledName*> targetsFor(const ParserTypes::MangledNames& targets,
                                                                                    const UEMeta::Hash& id) {
            std::vector<const ParserTypes::MangledNames::MangledName*> matches;
            for (const auto& target : targets.mangled_names()) {
                if (UEMeta::Hash{target.decl_id()} == id)
                    matches.push_back(&target);
            }
            return matches;
        }

        static void expectMangledTarget(const ParserTypes::MangledNames& targets, const UEMeta::Hash& id, std::string_view name,
                                        std::optional<std::string_view> c2 = std::nullopt) {
            SCOPED_TRACE(c2.value_or(name));
            const auto matches = targetsFor(targets, id);
            ASSERT_EQ(matches.size(), 1u);
            EXPECT_EQ(matches.front()->mangled_name(), name);
            EXPECT_EQ(matches.front()->has_mangled_c2(), c2.has_value());
            if (c2)
                EXPECT_EQ(matches.front()->mangled_c2(), *c2);
        }

    };

    TEST_F(MethodDeclWrapperTest, TrailingRequiresClausesDistinguishMembersWithoutTheirOwnTemplateParameters) {
        const auto functions = parse(R"cpp(
            template<class T> concept Small = sizeof(T) <= 4;
            template<class T> concept Large = sizeof(T) > 4;
            template<class T> struct Owner {
                void choose() requires Small<T>;
                void choose() requires Large<T>;
                template<Small U> void constrained(U) requires Large<T>;
            };
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        const auto* small = serialize(functions[0]);
        const auto* large = serialize(functions[1]);
        EXPECT_EQ(small->common().template_details().parameters_size(), 0);
        EXPECT_EQ(small->common().template_details().requirement(), "Small<T>");
        EXPECT_EQ(large->common().template_details().requirement(), "Large<T>");
        EXPECT_NE(small->func_id().SerializeAsString(), large->func_id().SerializeAsString());
        const auto& constrained = serialize(functions[2])->common().template_details();
        ASSERT_EQ(constrained.parameters_size(), 1);
        EXPECT_EQ(constrained.parameters(0).constraint(), "Small");
        EXPECT_EQ(constrained.requirement(), "Large<T>");
    }

    TEST_F(MethodDeclWrapperTest, MethodPreservesCompleteCommonDataQualifiersAccessArenaAndOwnership) {
        const auto functions = parse("namespace N { class Owner { public: int read(int index = 2) const volatile &; }; }");
        ASSERT_EQ(functions.size(), 1u);
        auto traits              = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "int");
        *traits.add_parameters() = parameter("index", "int", "2");
        const auto expected      =
            expectedMethod("read", functionId("::N::Owner::read", "(int) const volatile &"), traits, ParserTypes::ACCESS_SPECIFIER_PUBLIC, true, true);
        const auto  before  = outputFiles();
        const auto* message = serialize(functions[0], true);
        ASSERT_NE(message, nullptr);
        EXPECT_EQ(message->GetArena(), arena.get());
        EXPECT_EQ(message->common().GetArena(), arena.get());
        expectProto(*message, expected);
        expectUnregistered(functions[0]);
        EXPECT_EQ(UEMeta::DeclDb::queryDecl(functionId("::N::Owner::read", "(int) const volatile &")), nullptr);
        EXPECT_EQ(outputFiles(), before);
    }

    TEST_F(MethodDeclWrapperTest, ExplicitAndDefaultAccessArePreservedIncludingFallbackForUnsetAccess) {
        const auto functions = parse(R"cpp(
            struct Structure { void default_public(); protected: void protected_method(); private: void private_method(); };
            class Class { void default_private(); public: void public_method(); };
        )cpp");
        ASSERT_EQ(functions.size(), 5u);
        const std::vector<std::string> names{"default_public", "protected_method", "private_method", "default_private", "public_method"};
        const std::vector<std::string> owners{"Structure", "Structure", "Structure", "Class", "Class"};
        const std::vector<ParserTypes::AccessSpecifier> access{
            ParserTypes::ACCESS_SPECIFIER_PUBLIC, ParserTypes::ACCESS_SPECIFIER_PROTECTED,
            ParserTypes::ACCESS_SPECIFIER_PRIVATE, ParserTypes::ACCESS_SPECIFIER_PRIVATE,
            ParserTypes::ACCESS_SPECIFIER_PUBLIC
        };
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(names[index]);
            const auto expected = expectedMethod(names[index], functionId("::" + owners[index] + "::" + names[index]), methodCommon(), access[index]);
            expectProto(*serialize(functions[index]), expected);
            if (index == 0 || index == 3) {
                // Exercise the documented parent-kind fallback on an AST with unset access.
                functions[index]->setAccess(clang::AS_none);
                expectProto(*serialize(functions[index]), expected);
            }
        }
    }

    TEST_F(MethodDeclWrapperTest, ConstructorsDestructorsConversionsAndStaticMembersHaveDistinctCompleteRepresentations) {
        const auto functions = parse(R"cpp(struct Owner {
            Owner(); explicit Owner(int value); explicit(false) Owner(double value); ~Owner();
            explicit operator bool() const; operator int() volatile; static int create(int value);
        };)cpp");
        ASSERT_EQ(functions.size(), 7u);
        const std::vector<std::string> names{"Owner", "Owner", "Owner", "~Owner", "operator bool", "operator int", "create"};
        const std::vector<std::string> signatures{"()", "(int)", "(double)", "()", "() const", "() volatile", "(int)"};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            ParserTypes::FunctionCommon traits;
            if (index < 3) {
                traits                        = methodCommon(ParserTypes::FUNCTION_KIND_CONSTRUCTOR, std::nullopt);
                *traits.mutable_is_explicit() = boolean(index == 1);
                if (index != 0)
                    *traits.add_parameters() = parameter("value", index == 1 ? "int" : "double");
            }
            else if (index == 3)
                traits = methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt);
            else if (index < 6) {
                traits                        = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER_CONVERSION, index == 4 ? "bool" : "int");
                *traits.mutable_is_explicit() = boolean(index == 4);
            }
            else {
                traits                   = methodCommon(ParserTypes::FUNCTION_KIND_STATIC_MEMBER, "int", ParserTypes::FUN_VAR_STORAGE_CLASS_STATIC);
                *traits.add_parameters() = parameter("value", "int");
            }
            const auto expected = expectedMethod(names[index], functionId("::Owner::" + names[index], signatures[index]), traits,
                                                 ParserTypes::ACCESS_SPECIFIER_PUBLIC, index == 4, index == 5);
            expectProto(*serialize(functions[index]), expected);
        }
    }

    TEST_F(MethodDeclWrapperTest, ConversionNameUsesTheQualifiedCanonicalTargetNotAnAlias) {
        const auto functions =
            parse("namespace A { struct Result {}; using Alias = Result; } namespace B { struct Source { operator A::Alias() const; }; }");
        ASSERT_EQ(functions.size(), 1u);
        auto traits = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER_CONVERSION, "::A::Alias");
        traits.mutable_return_type()->clear_is_builtin_or_template();
        *traits.mutable_return_type()->mutable_is_unknown() = boolean(true);
        *traits.mutable_is_explicit() = boolean(false);
        const auto expected           = expectedMethod("operator ::A::Result", functionId("::B::Source::operator A::Result", "() const"), traits,
                                                       ParserTypes::ACCESS_SPECIFIER_PUBLIC, true);
        expectProto(*serialize(functions[0]), expected);
    }

    TEST_F(MethodDeclWrapperTest, PrintsConstructorsAndDestructorsOfArrayPartialSpecializations) {
        const auto functions = parse(R"cpp(
            template<class T> struct Box;
            template<class T, int N> struct Box<T[N]> { Box(); ~Box(); };
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        auto& context = functions.front()->getASTContext();
        auto policy = context.getPrintingPolicy();
        policy.FullyQualifiedName = true;
        context.setPrintingPolicy(policy);

        const auto* constructor = serialize(functions[0]);
        const auto* destructor = serialize(functions[1]);
        EXPECT_TRUE(constructor->name().starts_with("Box"));
        EXPECT_TRUE(destructor->name().starts_with("~Box"));
        EXPECT_NE(constructor->func_id().SerializeAsString(), destructor->func_id().SerializeAsString());
    }

    TEST_F(MethodDeclWrapperTest, CvAndReferenceQualifiersDistinguishOtherwiseIdenticalOverloads) {
        const auto functions = parse("struct Owner { int value() &; int value() const &; int value() volatile &; int value() &&; };");
        ASSERT_EQ(functions.size(), 4u);
        const std::vector<std::string> signatures{"() &", "() const &", "() volatile &", "() &&"};
        std::vector<UEMeta::Hash>      ids;
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            const auto id       = functionId("::Owner::value", signatures[index]);
            const auto expected = expectedMethod("value", id, methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "int"),
                                                 ParserTypes::ACCESS_SPECIFIER_PUBLIC, index == 1, index == 2);
            expectProto(*serialize(functions[index]), expected);
            EXPECT_EQ(std::find(ids.begin(), ids.end(), id), ids.end());
            ids.push_back(id);
        }
    }

    TEST_F(MethodDeclWrapperTest, MangledTargetsIncludeBothVariadicOverloadsAndSkipIneligibleFunctions) {
        const auto functions = parse(R"cpp(
            struct MangleTargets {
                void call(int);
                void call(int, ...);
                void deleted() = delete;
                consteval int immediate() { return 1; }
                MangleTargets();
                ~MangleTargets();
            };
            consteval int immediate_free() { return 2; }
        )cpp");
        ASSERT_EQ(functions.size(), 7u);
        std::vector<UEMeta::Hash> fixture_ids;
        for (auto* method : llvm::ArrayRef(functions).drop_back()) {
            const auto* message = serialize(method);
            ASSERT_NE(message, nullptr);
            fixture_ids.emplace_back(message->func_id());
        }
        const auto* immediate = UEMeta::FunctionDeclWrapper{functions.back(), arena}.toIntermediateRepresentation();
        fixture_ids.emplace_back(immediate->metadata().decl_id());

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        const std::vector<UEMeta::Hash> expected{functionId("::MangleTargets::call", "(int)"),
                                                functionId("::MangleTargets::call", "(int,...)"),
                                                functionId("::MangleTargets::MangleTargets")};
        std::vector<UEMeta::Hash> actual;
        for (const auto& target : targets.mangled_names()) {
            const UEMeta::Hash id{target.decl_id()};
            if (std::ranges::contains(fixture_ids, id))
                actual.push_back(id);
        }
        EXPECT_TRUE(std::is_permutation(actual.begin(), actual.end(), expected.begin(), expected.end()));
    }

    TEST_F(MethodDeclWrapperTest, MangledTargetsUseEachAstContextsAbi) {
        const auto msvc_functions    = parse("void windows_mangle_fixture();");
        const auto itanium_functions = parse("void itanium_mangle_fixture();", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(msvc_functions.size(), 1u);
        ASSERT_EQ(itanium_functions.size(), 1u);
        const auto msvc_id    = functionId("::windows_mangle_fixture");
        const auto itanium_id = functionId("::itanium_mangle_fixture");
        UEMeta::MangleDb::registerMangledName(msvc_functions.front(), msvc_id);
        UEMeta::MangleDb::registerMangledName(itanium_functions.front(), itanium_id);

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        expectMangledTarget(targets, msvc_id, "?windows_mangle_fixture@@YAXXZ");
        expectMangledTarget(targets, itanium_id, "_Z22itanium_mangle_fixturev");
    }

    TEST_F(MethodDeclWrapperTest, MicrosoftConstructorTargetsUseOneNamePerOverload) {
        const auto functions = parse(R"cpp(
            struct MsvcCtor {
                __declspec(dllexport) MsvcCtor(int value = 42) {}
                explicit MsvcCtor(double value) {}
            };
            struct MsvcAbstract {
                MsvcAbstract();
                virtual void pure() = 0;
            };
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        for (auto* constructor : llvm::ArrayRef(functions).drop_back())
            ASSERT_NE(serialize(constructor), nullptr);
        ASSERT_NE(serialize(functions.front()), nullptr);

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        expectMangledTarget(targets, functionId("::MsvcCtor::MsvcCtor", "(int)"), "??0MsvcCtor@@QEAA@H@Z");
        expectMangledTarget(targets, functionId("::MsvcCtor::MsvcCtor", "(double)"), "??0MsvcCtor@@QEAA@N@Z");
        expectMangledTarget(targets, functionId("::MsvcAbstract::MsvcAbstract"), "??0MsvcAbstract@@QEAA@XZ");
        EXPECT_TRUE(std::ranges::none_of(targets.mangled_names(), [](const auto& target) {
            return target.mangled_name().starts_with("??_FMsvcCtor@@");
        }));
    }

    TEST_F(MethodDeclWrapperTest, ItaniumConstructorTargetsIncludeOnlyApplicableVariants) {
        const auto functions = parse(R"cpp(
            struct ItaniumCtor { ItaniumCtor(int); };
            struct ItaniumAbstract {
                ItaniumAbstract();
                virtual void pure() = 0;
            };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        ASSERT_NE(serialize(functions[0]), nullptr);
        ASSERT_NE(serialize(functions[1]), nullptr);
        ASSERT_NE(serialize(functions[0]), nullptr);

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        expectMangledTarget(targets, functionId("::ItaniumCtor::ItaniumCtor", "(int)"), "_ZN11ItaniumCtorC1Ei", "_ZN11ItaniumCtorC2Ei");
        expectMangledTarget(targets, functionId("::ItaniumAbstract::ItaniumAbstract"), "", "_ZN15ItaniumAbstractC2Ev");
    }

    TEST_F(MethodDeclWrapperTest, WindowsGnuConstructorTargetsUseTheItaniumAbi) {
        const auto functions = parse("struct GnuWinCtor { GnuWinCtor(); };", {"--target=x86_64-w64-windows-gnu"});
        ASSERT_EQ(functions.size(), 1u);
        ASSERT_NE(serialize(functions.front()), nullptr);

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        expectMangledTarget(targets, functionId("::GnuWinCtor::GnuWinCtor"), "_ZN10GnuWinCtorC1Ev", "_ZN10GnuWinCtorC2Ev");
    }

    TEST_F(MethodDeclWrapperTest, ConstructorTargetsSkipDeletedDependentAndConstevalDeclarations) {
        const auto functions = parse(R"cpp(
            struct EligibleCtor {
                constexpr EligibleCtor() = default;
                EligibleCtor(int) = delete;
                consteval EligibleCtor(long) {}
            };
            template <class T> struct DependentCtor { DependentCtor(T); };
        )cpp");
        ASSERT_EQ(functions.size(), 4u);
        ASSERT_NE(serialize(functions.front()), nullptr);
        std::vector<UEMeta::Hash> skipped_ids;
        for (auto* constructor : llvm::ArrayRef(functions).drop_front()) {
            const auto* message = serialize(constructor);
            ASSERT_NE(message, nullptr);
            skipped_ids.emplace_back(message->func_id());
        }

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        expectMangledTarget(targets, functionId("::EligibleCtor::EligibleCtor"), "??0EligibleCtor@@QEAA@XZ");
        for (const auto& id : skipped_ids)
            EXPECT_TRUE(targetsFor(targets, id).empty());
    }

    TEST_F(MethodDeclWrapperTest, MicrosoftRejectsEmptyConstructorNamesAndItaniumSkipsThem) {
        // LLVM strips this marker from an assembly label to suppress the target prefix.
        const auto msvc = parse(R"cpp(struct EmptyMsvcCtor { EmptyMsvcCtor() asm("\001"); };)cpp");
        ASSERT_EQ(msvc.size(), 1u);
        EXPECT_THROW((void)serialize(msvc.front()), UEMeta::DeclException<clang::CXXConstructorDecl>);

        const auto itanium = parse(R"cpp(
            struct EmptyItaniumCtor { EmptyItaniumCtor() asm("\001"); };
            struct EmptyItaniumAbstract {
                EmptyItaniumAbstract() asm("\001");
                virtual void pure() = 0;
            };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(itanium.size(), 3u);
        ASSERT_NE(serialize(itanium[0]), nullptr);
        ASSERT_NE(serialize(itanium[1]), nullptr);

        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        EXPECT_TRUE(targetsFor(targets, functionId("::EmptyMsvcCtor::EmptyMsvcCtor")).empty());
        EXPECT_TRUE(targetsFor(targets, functionId("::EmptyItaniumCtor::EmptyItaniumCtor")).empty());
        EXPECT_TRUE(targetsFor(targets, functionId("::EmptyItaniumAbstract::EmptyItaniumAbstract")).empty());
    }

    TEST_F(MethodDeclWrapperTest, ConstructorTargetsAreOnlyRegisteredInCompileCommandMode) {
        const auto functions = parse(R"cpp(
            struct CacheModeCtor { CacheModeCtor(); };
            struct ReplModeCtor { ReplModeCtor(); };
        )cpp");
        ASSERT_EQ(functions.size(), 2u);

        auto& config = UEMeta::Config::getConfig();
        using Mode = UEMeta::Config::Mode;
        const auto previous_mode = config.getMode();
        const llvm::scope_exit restore_mode{[&config, previous_mode] { config.setModeForTesting(previous_mode); }};
        config.setModeForTesting(Mode::Parser_Cache);
        const auto* cache_ctor = serialize(functions[0]);
        ASSERT_NE(cache_ctor, nullptr);
        UEMeta::MangleDb::serializeMangledNames();
        EXPECT_TRUE(outputFiles().empty());
        config.setModeForTesting(Mode::Repl);
        const auto* repl_ctor = serialize(functions[1]);
        ASSERT_NE(repl_ctor, nullptr);
        UEMeta::MangleDb::serializeMangledNames();
        EXPECT_TRUE(outputFiles().empty());

        config.setModeForTesting(Mode::Parser_CC);
        ParserTypes::MangledNames targets;
        ASSERT_TRUE(serializeAndReadMangledTargets(targets));
        EXPECT_TRUE(targetsFor(targets, UEMeta::Hash{cache_ctor->func_id()}).empty());
        EXPECT_TRUE(targetsFor(targets, UEMeta::Hash{repl_ctor->func_id()}).empty());
    }

    TEST_F(MethodDeclWrapperTest, DeletedAndDefaultedMembersRetainDefinitionAndEvaluationFlags) {
        const auto functions = parse("struct Owner { constexpr Owner() = default; constexpr ~Owner() = default; void removed() = delete; };");
        ASSERT_EQ(functions.size(), 3u);
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            const auto kind = index == 0
                                  ? ParserTypes::FUNCTION_KIND_CONSTRUCTOR
                                  : index == 1
                                  ? ParserTypes::FUNCTION_KIND_DESTRUCTOR
                                  : ParserTypes::FUNCTION_KIND_MEMBER;
            auto traits = methodCommon(kind, index < 2 ? std::nullopt : std::optional<std::string_view>{"void"});
            *traits.mutable_definition_kind() = versioned<ParserTypes::VersionedFunctionDefinitionKind>(
                index < 2 ? ParserTypes::FUNCTION_DEFINITION_DEFAULTED : ParserTypes::FUNCTION_DEFINITION_DELETED);
            *traits.mutable_consteval_kind() = versioned<ParserTypes::VersionedConstantEvaluationKind>(
                index < 2 ? ParserTypes::CONSTANT_EVALUATION_CONSTEXPR : ParserTypes::CONSTANT_EVALUATION_NONE);
            if (index == 0)
                *traits.mutable_is_explicit() = boolean(false);
            const std::string name = index == 0 ? "Owner" : index == 1 ? "~Owner" : "removed";
            expectProto(*serialize(functions[index]),
                        expectedMethod(name, functionId("::Owner::" + name), traits, ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, index == 2));
        }
    }

    TEST_F(MethodDeclWrapperTest, VirtualMethodsOmitUnknownLocationsAndIncludeExactKnownSlots) {
        const auto functions = parse("struct Base { virtual void first(); virtual void pure() = 0; virtual ~Base(); };");
        ASSERT_EQ(functions.size(), 3u);
        const std::vector<std::string> names{"first", "pure", "~Base"};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            auto traits   = index == 2 ? methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt) : methodCommon();
            auto expected =
                expectedMethod(names[index], functionId("::Base::" + names[index]), traits, ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false,
                               index == 1 ? ParserTypes::FUNCTION_VIRTUALITY_PURE : ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
            expectProto(*serialize(functions[index], false), expected);
            simpleLocation(expected, index);
            expectProto(*serialize(functions[index], true), expected);
        }
    }

    TEST_F(MethodDeclWrapperTest, OverridesUseTheSecondaryBaseVfptrOffset) {
        const auto functions = parse(
            "struct Left { virtual void left(); }; struct Right { virtual void right(); }; struct Derived : Left, Right { void right() override; };");
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("right", functionId("::Derived::right"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        // On Windows x64 each base contributes one eight-byte vfptr.
        multipleLocation(expected, 0, 8);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, SingleNonVirtualInheritanceChainsUseSimpleDispatch) {
        const auto functions = parse(R"cpp(
            struct Base { virtual void first(); virtual void run(); };
            struct Middle : Base {};
            struct Derived : Middle { void run() override; };
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("run", functionId("::Derived::run"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        simpleLocation(expected, 1);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, PrimaryBaseOverridesInMultipleInheritanceKeepMultipleDispatchAtZeroOffset) {
        const auto functions = parse(R"cpp(
            struct Left { virtual void left(); };
            struct Right { virtual void right(); };
            struct Derived : Left, Right { void left() override; };
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("left", functionId("::Derived::left"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        multipleLocation(expected, 0, 0);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, SingleDirectBaseRetainsIndirectMultipleInheritanceDispatch) {
        const auto functions = parse(R"cpp(
            struct Left { virtual void left(); };
            struct Right { virtual void right(); };
            struct Combined : Left, Right {};
            struct Derived : Combined { void right() override; };
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("right", functionId("::Derived::right"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        multipleLocation(expected, 0, 8);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, VirtualInheritanceIsRejectedBeforeDispatchOnBothAbis) {
        using MethodError = UEMeta::DeclException<clang::CXXMethodDecl>;
        for (const auto* target : {"--target=x86_64-pc-windows-msvc", "--target=i686-pc-windows-msvc",
                                   "--target=x86_64-unknown-linux-gnu", "--target=i686-unknown-linux-gnu"}) {
            SCOPED_TRACE(target);
            const auto functions = parse(R"cpp(
                struct Base { virtual void run(); virtual ~Base(); };
                struct Left : virtual Base { void run() override; void ordinary(); };
                struct Right : virtual Base {};
                struct Diamond : Left, Right { void run() override; ~Diamond() override; };
                struct Further : Left { void run() override; };
                template<class T> struct Dependent : virtual T { void ordinary(); };
            )cpp", {target});
            ASSERT_EQ(functions.size(), 8u);
            // Base is usable on its own even though other records inherit it virtually.
            EXPECT_TRUE(serialize(functions[0], true)->has_virtual_dispatch());
            for (std::size_t index = 2; index < functions.size(); ++index) {
                SCOPED_TRACE(index);
                EXPECT_THROW((void)serialize(functions[index], true), MethodError);
                EXPECT_THROW((void)serialize(functions[index], false), MethodError);
            }
        }
    }

    TEST_F(MethodDeclWrapperTest, DeletingDestructorDispatchIncludesTheSecondaryBaseThisAdjustment) {
        const auto functions = parse(R"cpp(
            struct Left { virtual void left(); };
            struct Right { virtual ~Right(); };
            struct Derived : Left, Right { ~Derived() override; };
        )cpp");
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("~Derived", functionId("::Derived::~Derived"),
                                       methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt),
                                       ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        multipleLocation(expected, 0, 8);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, DeletingDestructorSlotWorksWithTheOlderClangWindowsAbi) {
        const auto functions = parse("struct Lifetime { virtual ~Lifetime(); };", {"-fclang-abi-compat=21"});
        ASSERT_EQ(functions.size(), 1u);
        const auto& context = functions[0]->getASTContext();
        ASSERT_FALSE(context.getTargetInfo().emitVectorDeletingDtors(context.getLangOpts()));
        auto expected =
            expectedMethod("~Lifetime", functionId("::Lifetime::~Lifetime"), methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt),
                           ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        simpleLocation(expected, 0);
        expectProto(*serialize(functions[0], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, WindowsGnuUsesItaniumDispatchDespiteBeingAWindowsTarget) {
        // Select by ABI rather than assuming all Windows targets use the Microsoft ABI.
        const auto functions = parse("struct Owner { virtual void run(); };", {"--target=x86_64-w64-windows-gnu"});
        ASSERT_EQ(functions.size(), 1u);
        auto expected = expectedMethod("run", functionId("::Owner::run"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false,
                                       ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        expectProto(*serialize(functions[0], false), expected);
        simpleLocation(expected, 0);
        expectProto(*serialize(functions[0], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, ItaniumSlotsAreRelativeToTheAddressPointAndIncludeBothDestructorEntries) {
        for (const auto* target : {"--target=x86_64-unknown-linux-gnu", "--target=i686-unknown-linux-gnu"}) {
            SCOPED_TRACE(target);
            const auto functions = parse(R"cpp(
                struct Base { virtual void first(); virtual void pure() = 0; virtual ~Base(); virtual void last(); };
            )cpp", {target});
            ASSERT_EQ(functions.size(), 4u);
            const std::vector<std::string> names{"first", "pure", "~Base", "last"};
            // The vptr skips RTTI/offset-to-top; the complete destructor occupies slot 2.
            const std::vector<uint64_t> slots{0, 1, 3, 4};
            for (std::size_t index = 0; index < functions.size(); ++index) {
                SCOPED_TRACE(names[index]);
                auto traits = index == 2 ? methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt) : methodCommon();
                auto expected = expectedMethod(names[index], functionId("::Base::" + names[index]), traits,
                                               ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false,
                                               index == 1 ? ParserTypes::FUNCTION_VIRTUALITY_PURE : ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
                expectProto(*serialize(functions[index], false), expected);
                simpleLocation(expected, slots[index]);
                expectProto(*serialize(functions[index], true), expected);
            }
        }
    }

    TEST_F(MethodDeclWrapperTest, ItaniumSingleInheritanceKeepsTheInheritedPrimarySlot) {
        const auto functions = parse(R"cpp(
            struct Base { virtual void first(); virtual void run(); };
            struct Middle : Base {};
            struct Derived : Middle { void run() override; };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("run", functionId("::Derived::run"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        simpleLocation(expected, 1);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, ItaniumSecondaryBaseOverridesUseTheOwnersPrimaryVtable) {
        const auto functions = parse(R"cpp(
            struct Left { virtual void left(); };
            struct Right { virtual void right(); };
            struct Combined : Left, Right {};
            struct Derived : Combined { void right() override; };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("right", functionId("::Derived::right"), methodCommon(), ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false,
                                       false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        // Right's secondary vtable contains an adjusting thunk, but Derived has its own slot.
        multipleLocation(expected, 1, 0);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, ItaniumCovariantReturnUsesTheDerivedSlotWithoutReturnAdjustment) {
        const auto functions = parse(R"cpp(
            struct Prefix { long long padding; };
            struct Result { int value; };
            struct DerivedResult : Prefix, Result {};
            struct Base { virtual Result* clone(); };
            struct Derived : Base { DerivedResult* clone() override; };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 2u);
        ParserTypes::MemberFunction expected;
        // Slot 0 adjusts DerivedResult* to Result* for Base callers; Derived callers need slot 1.
        simpleLocation(expected, 1);
        const auto* actual = serialize(functions[1], true);
        ASSERT_TRUE(actual->has_virtual_dispatch());
        expectProto(actual->virtual_dispatch(), expected.virtual_dispatch());
    }

    TEST_F(MethodDeclWrapperTest, ItaniumDeletingDestructorFromASecondaryBaseUsesThePrimaryVtable) {
        const auto functions = parse(R"cpp(
            struct Left { virtual void left(); };
            struct Right { virtual ~Right(); };
            struct Derived : Left, Right { ~Derived() override; };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        auto expected = expectedMethod("~Derived", functionId("::Derived::~Derived"),
                                       methodCommon(ParserTypes::FUNCTION_KIND_DESTRUCTOR, std::nullopt),
                                       ParserTypes::ACCESS_SPECIFIER_PUBLIC, false, false, false, ParserTypes::FUNCTION_VIRTUALITY_VIRTUAL);
        // Left::left is slot 0, followed by Derived's complete and deleting destructors.
        multipleLocation(expected, 2, 0);
        expectProto(*serialize(functions[2], true), expected);
    }

    TEST_F(MethodDeclWrapperTest, ItaniumNonVirtualAndDependentMethodsOmitDispatch) {
        const auto functions = parse(R"cpp(
            struct Owner { void ordinary(); static void factory(); };
            template<class T> struct Abstract { virtual T get() const = 0; };
        )cpp", {"--target=x86_64-unknown-linux-gnu"});
        ASSERT_EQ(functions.size(), 3u);
        for (std::size_t index = 0; index < functions.size(); ++index) {
            SCOPED_TRACE(index);
            EXPECT_FALSE(serialize(functions[index], index < 2)->has_virtual_dispatch());
        }
    }

    TEST_F(MethodDeclWrapperTest, HashPrinterInheritsEnclosingParametersOnEntry) {
        const auto methods = parse("template<class A, class B> struct Owner { template<class C> void f(B, C); };");
        ASSERT_EQ(methods.size(), 1u);
        const auto* method = llvm::cast<clang::CXXMethodDecl>(methods.front());
        UEMeta::TemplateHashPrinter owner(method->getParent());
        const auto* owner_params = method->getParent()->getDescribedTemplateParams();
        const auto& spellings = owner.getTemplateContext().getSpellings();
        EXPECT_EQ(spellings.at(owner_params->getParam(1)), "@1");

        UEMeta::TemplateHashPrinter printer(method, owner.getTemplateContext());
        EXPECT_EQ(&printer.getTemplateContext().getSpellings(), &spellings);
        EXPECT_EQ(spellings.at(method->getDescribedTemplateParams()->getParam(0)), "@2");
        const auto owner_type = method->getParamDecl(0)->getType();

        EXPECT_EQ(printer.getTypeHash(owner_type.getCanonicalType()), "@1");
        EXPECT_EQ(printer.getTypeHash(owner_type), "@1");
        EXPECT_EQ(printer.getTypeHash(method->getParamDecl(1)->getType()), "@2");
        const UEMeta::TemplateHashPrinter standalone(method);
        const auto* local = method->getDescribedTemplateParams()->getParam(0);
        EXPECT_EQ(standalone.getTemplateContext().getSpellings(), (UEMeta::TemplateContext::Spellings{{local, "@0"}}));
    }

    TEST_F(MethodDeclWrapperTest, CanonicalTemplateTypePointerIsSharedAcrossSiblingScopes) {
        const auto functions = parse(R"cpp(
            template<class T> struct Owner {
                template<class A> struct Left { template<class C> void f(C); };
                template<class A, class B> struct Right { template<class D> void g(D); };
            };
        )cpp");
        ASSERT_EQ(functions.size(), 2u);
        const auto* left = llvm::cast<clang::CXXMethodDecl>(functions[0]);
        const auto* right = llvm::cast<clang::CXXMethodDecl>(functions[1]);
        const auto left_type = left->getParamDecl(0)->getType().getCanonicalType();
        const auto right_type = right->getParamDecl(0)->getType().getCanonicalType();
        ASSERT_EQ(left_type.getTypePtr(), right_type.getTypePtr());

        const UEMeta::TemplateHashPrinter owner(clang::Decl::castFromDeclContext(left->getParent()->getDeclContext()));
        const UEMeta::TemplateHashPrinter left_owner(left->getParent(), owner.getTemplateContext());
        const UEMeta::TemplateHashPrinter right_owner(right->getParent(), owner.getTemplateContext());
        EXPECT_EQ(UEMeta::TemplateHashPrinter(left, left_owner.getTemplateContext()).getTypeHash(left_type), "@2");
        EXPECT_EQ(UEMeta::TemplateHashPrinter(right, right_owner.getTemplateContext()).getTypeHash(right_type), "@3");
    }

    TEST_F(MethodDeclWrapperTest, DependentVirtualMethodsPreserveTypesWithoutInventingLayout) {
        const auto functions = parse("template<class T> struct Owner { virtual T get() const = 0; };");
        ASSERT_EQ(functions.size(), 1u);
        auto expected = expectedMethod("get", functionId("::Owner<@0>::get", "() const"), methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "T"),
                                       ParserTypes::ACCESS_SPECIFIER_PUBLIC, true, false, false, ParserTypes::FUNCTION_VIRTUALITY_PURE);
        expectProto(*serialize(functions[0]), expected);
    }

    TEST_F(MethodDeclWrapperTest, MemberTemplatesAndSpecializationsDoNotReferenceTopLevelFunctionIds) {
        const auto functions = parse("struct Owner { template<class T> T select(T value); }; template<> int Owner::select<int>(int value);");
        ASSERT_EQ(functions.size(), 2u);
        auto primary_traits                        = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "T");
        *primary_traits.add_parameters()           = parameter("value", "T");
        *primary_traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
            parameters {
                kind: TEMPLATE_PARAMETER_KIND_CLASS
                type { type_name { versions { source_versions: "test-version" value: "T" } } is_builtin_or_template: true }
            }
        )pb");
        const auto primary_id                      = functionId("::Owner::select", "(@0)<typename><> -> @0");
        expectProto(*serialize(functions[0]), expectedMethod("select", primary_id, primary_traits));
        expectUnregistered(functions[0]);
        // Even if a caller erroneously registers a member, no top-level reference should leak into its specialization.
        UEMeta::DeclDb::addDeclIdentity(functions[0], primary_id);
        auto specialized_traits                        = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "int");
        *specialized_traits.add_parameters()           = parameter("value", "int");
        *specialized_traits.mutable_template_details() = proto<ParserTypes::TemplateDetails>(R"pb(
            specialization_kind: TEMPLATE_SPECIALIZATION_EXPLICIT
            specialized_parameters {
                kind: TEMPLATE_PARAMETER_KIND_SPEC_CONCRETE_TYPE
                type { type_name { versions { source_versions: "test-version" value: "int" } } is_builtin_or_template: true }
            }
        )pb");
        expectProto(*serialize(functions[1]), expectedMethod("select", functionId("::Owner::select", "(int)<><int> -> int", primary_id), specialized_traits));
        expectUnregistered(functions[1]);
    }

    TEST_F(MethodDeclWrapperTest, InheritedTopLevelRepresentationStillDoesNotRegisterAMemberIdentity) {
        const auto functions = parse("struct Owner { int read() const; };");
        ASSERT_EQ(functions.size(), 1u);
        auto*                                  method     = llvm::cast<clang::CXXMethodDecl>(functions[0]);
        const auto*                            message    = MethodDeclWrapper{method, arena}.toIntermediateRepresentation();
        ParserTypes::TLFreeFunctionDeclaration expected;
        *expected.mutable_metadata() = metadata("::Owner::read", functionId("::Owner::read", "() const"), 0);
        *expected.mutable_common()   = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "int");
        expectProto(*message, expected);
        expectUnregistered(method);
    }

    TEST_F(MethodDeclWrapperTest, MethodDefinitionsPreserveBodiesDefaultsAndConstantEvaluation) {
        const auto functions = parse(R"cpp(struct Owner {
            constexpr int constant(int value = 2) const { return value + 1; }
            consteval int immediate(int value) const { return value * 2; }
        };)cpp");
        ASSERT_EQ(functions.size(), 2u);
        const std::vector<std::string> names{"constant", "immediate"};
        const std::vector<std::string> bodies{"{\n    return value + 1;\n}\n", "{\n    return value * 2;\n}\n"};
        for (std::size_t index = 0; index < functions.size(); ++index) {
            auto traits                         = methodCommon(ParserTypes::FUNCTION_KIND_MEMBER, "int");
            *traits.add_parameters()            = parameter("value", "int", index == 0 ? std::optional<std::string_view>{"2"} : std::nullopt);
            *traits.mutable_inline_definition() = versioned<ParserTypes::VersionedString>(bodies[index]);
            *traits.mutable_consteval_kind()    = versioned<ParserTypes::VersionedConstantEvaluationKind>(
                index == 0 ? ParserTypes::CONSTANT_EVALUATION_CONSTEXPR : ParserTypes::CONSTANT_EVALUATION_CONSTEVAL);
            expectProto(*serialize(functions[index]), expectedMethod(names[index], functionId("::Owner::" + names[index], "(int) const"), traits,
                                                                     ParserTypes::ACCESS_SPECIFIER_PUBLIC, true));
        }
    }
} // namespace
