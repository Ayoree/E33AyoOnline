// Blueprint bytecode as the engine keeps it in memory: statements, whole functions and walks.
#include <e33/ue/script.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace script = e33::ue::script;
using e33::ue::FName;
using e33::ue::UObject;

namespace
{

// The EExprToken values the tests write
namespace ex
{
constexpr std::uint8_t local_variable = 0x00;
constexpr std::uint8_t instance_variable = 0x01;
constexpr std::uint8_t return_ = 0x04;
constexpr std::uint8_t jump = 0x06;
constexpr std::uint8_t jump_if_not = 0x07;
constexpr std::uint8_t assert_ = 0x09;
constexpr std::uint8_t nothing = 0x0B;
constexpr std::uint8_t nothing_int32 = 0x0C;
constexpr std::uint8_t let = 0x0F;
constexpr std::uint8_t bit_field_const = 0x11;
constexpr std::uint8_t let_bool = 0x14;
constexpr std::uint8_t end_function_parms = 0x16;
constexpr std::uint8_t self = 0x17;
constexpr std::uint8_t context = 0x19;
constexpr std::uint8_t virtual_function = 0x1B;
constexpr std::uint8_t final_function = 0x1C;
constexpr std::uint8_t int_const = 0x1D;
constexpr std::uint8_t float_const = 0x1E;
constexpr std::uint8_t string_const = 0x1F;
constexpr std::uint8_t object_const = 0x20;
constexpr std::uint8_t name_const = 0x21;
constexpr std::uint8_t rotation_const = 0x22;
constexpr std::uint8_t vector_const = 0x23;
constexpr std::uint8_t byte_const = 0x24;
constexpr std::uint8_t int_one = 0x26;
constexpr std::uint8_t true_ = 0x27;
constexpr std::uint8_t false_ = 0x28;
constexpr std::uint8_t text_const = 0x29;
constexpr std::uint8_t transform_const = 0x2B;
constexpr std::uint8_t dynamic_cast_ = 0x2E;
constexpr std::uint8_t struct_const = 0x2F;
constexpr std::uint8_t end_struct_const = 0x30;
constexpr std::uint8_t set_array = 0x31;
constexpr std::uint8_t end_array = 0x32;
constexpr std::uint8_t unicode_string_const = 0x34;
constexpr std::uint8_t int64_const = 0x35;
constexpr std::uint8_t double_const = 0x37;
constexpr std::uint8_t cast = 0x38;
constexpr std::uint8_t set_map = 0x3B;
constexpr std::uint8_t end_map = 0x3C;
constexpr std::uint8_t map_const = 0x3F;
constexpr std::uint8_t end_map_const = 0x40;
constexpr std::uint8_t vector3f_const = 0x41;
constexpr std::uint8_t struct_member_context = 0x42;
constexpr std::uint8_t local_final_function = 0x46;
constexpr std::uint8_t local_out_variable = 0x48;
constexpr std::uint8_t instance_delegate = 0x4B;
constexpr std::uint8_t push_execution_flow = 0x4C;
constexpr std::uint8_t pop_execution_flow = 0x4D;
constexpr std::uint8_t computed_jump = 0x4E;
constexpr std::uint8_t pop_execution_flow_if_not = 0x4F;
constexpr std::uint8_t interface_context = 0x51;
constexpr std::uint8_t end_of_script = 0x53;
constexpr std::uint8_t wire_tracepoint = 0x5A;
constexpr std::uint8_t skip_offset_const = 0x5B;
constexpr std::uint8_t add_multicast_delegate = 0x5C;
constexpr std::uint8_t let_obj = 0x5F;
constexpr std::uint8_t bind_delegate = 0x61;
constexpr std::uint8_t call_multicast_delegate = 0x63;
constexpr std::uint8_t let_value_on_persistent_frame = 0x64;
constexpr std::uint8_t array_const = 0x65;
constexpr std::uint8_t end_array_const = 0x66;
constexpr std::uint8_t soft_object_const = 0x67;
constexpr std::uint8_t call_math = 0x68;
constexpr std::uint8_t switch_value = 0x69;
constexpr std::uint8_t array_get_by_ref = 0x6B;
} // namespace ex

// Writes bytecode with the in-memory operand sizes: pointers 8 bytes, FScriptName 12, code offsets 4, LWC doubles.
class Code
{
public:
	Code& op(std::uint8_t token)
	{
		bytes.push_back(std::byte{ token });
		return *this;
	}
	template<typename T> Code& raw(T value)
	{
		const auto* p = reinterpret_cast<const std::byte*>(&value);
		bytes.insert(bytes.end(), p, p + sizeof(T));
		return *this;
	}
	Code& pointer(const void* value)
	{
		return raw(value);
	}
	Code& name(std::uint32_t comparison, std::uint32_t number = 0)
	{
		return raw(comparison).raw(comparison).raw(number);
	}
	Code& offset(std::uint32_t value)
	{
		return raw(value);
	}
	Code& variable(const void* property)
	{
		return op(ex::local_variable).pointer(property);
	}
	Code& int_const(std::int32_t value)
	{
		return op(ex::int_const).raw(value);
	}
	Code& string(const char* text)
	{
		op(ex::string_const);
		for (const char* c = text; *c != 0; ++c)
		{
			raw(*c);
		}
		return raw('\0');
	}
	Code& end_parms()
	{
		return op(ex::end_function_parms);
	}
	// A call with no arguments
	Code& call(const void* function)
	{
		return op(ex::local_final_function).pointer(function).end_parms();
	}
	// A latent call: its FLatentActionInfo goes as a struct constant
	Code& latent_call(const void* function, const void* latent_struct)
	{
		return op(ex::final_function)
			.pointer(function)
			.op(ex::struct_const)
			.pointer(latent_struct)
			.raw(std::int32_t{ 24 })
			.op(ex::end_struct_const)
			.end_parms();
	}
	void patch(std::uint32_t at, std::uint32_t value)
	{
		std::memcpy(bytes.data() + at, &value, sizeof(value));
	}
	[[nodiscard]] std::uint32_t size() const noexcept
	{
		return static_cast<std::uint32_t>(bytes.size());
	}

	std::vector<std::byte> bytes;
};

// Distinct addresses to stand for engine objects
std::array<int, 16> things{};
const UObject* thing(std::size_t i)
{
	return reinterpret_cast<const UObject*>(&things[i]);
}

// Made-up functions for a walk: their bytecode, which one is the ubergraph, and an identity that changes when one is
// loaded again at the same address.
struct Functions
{
	std::map<const UObject*, const Code*> code;
	const UObject* ubergraph = nullptr;
	std::map<const UObject*, std::uint64_t> identities;

	[[nodiscard]] script::Source source()
	{
		return { .code =
					 [this](const UObject* function)
				 {
					 const auto found = code.find(function);
					 return found != code.end() ? std::span<const std::byte>(found->second->bytes)
												: std::span<const std::byte>();
				 },
			.ubergraph =
				[this](const UObject* function)
			{
				return function == ubergraph;
			},
			.identity =
				[this](const UObject* function)
			{
				const auto found = identities.find(function);
				return found != identities.end() ? found->second : std::uint64_t{ 0 };
			} };
	}
	// Finds calls of `hit`, follows the calls of the functions here
	[[nodiscard]] script::Rules rules(const UObject* hit)
	{
		return { .found =
					 [hit](const script::Call& call, const script::Decoded&)
				 {
					 return call.function == hit;
				 },
			.follow = [this](const script::Call& call) -> const UObject*
			{
				return code.contains(call.function) ? call.function : nullptr;
			} };
	}
};

} // namespace

TEST_CASE("every token's operands decode to the start of the next statement", "[ue][script]")
{
	const void* property = thing(0);
	const void* klass = thing(1);
	const void* function = thing(2);
	Code code;
	std::vector<std::uint32_t> starts;
	const auto next = [&]
	{
		starts.push_back(code.size());
		return std::ref(code);
	};
	next().get().op(ex::let).pointer(property).variable(property).int_const(7);
	next().get().op(ex::let_bool).variable(property).op(ex::true_);
	next().get().op(ex::let_obj).variable(property).op(ex::object_const).pointer(klass);
	next().get().op(ex::let_value_on_persistent_frame).pointer(property).op(ex::float_const).raw(1.5f);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::double_const).raw(2.5);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::int64_const).raw(std::int64_t{ 9 });
	next().get().op(ex::let).pointer(property).variable(property).op(ex::byte_const).raw(std::uint8_t{ 3 });
	next().get().op(ex::let).pointer(property).variable(property).op(ex::name_const).name(41, 2);
	next().get().op(ex::let).pointer(property).variable(property).string("hello");
	next().get().op(ex::let).pointer(property).variable(property).op(ex::unicode_string_const).raw(u'h').raw(u'\0');
	next().get().op(ex::let).pointer(property).variable(property).op(ex::vector_const).raw(1.0).raw(2.0).raw(3.0);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::rotation_const).raw(1.0).raw(2.0).raw(3.0);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::vector3f_const).raw(1.0f).raw(2.0f).raw(3.0f);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::transform_const);
	for (int i = 0; i < 10; ++i)
	{
		code.raw(0.0);
	}
	// Text: localized (source, key, namespace), then empty
	next().get().op(ex::let).pointer(property).variable(property).op(ex::text_const).raw(std::uint8_t{ 1 });
	code.string("source").string("key").string("namespace");
	next().get().op(ex::let).pointer(property).variable(property).op(ex::text_const).raw(std::uint8_t{ 0 });
	next().get().op(ex::let).pointer(property).variable(property).op(ex::soft_object_const).string("/Game/X.X");
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::cast)
		.raw(std::uint8_t{ 2 })
		.variable(property);
	next().get().op(ex::let_obj).variable(property).op(ex::dynamic_cast_).pointer(klass).variable(property);
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::struct_member_context)
		.pointer(property)
		.variable(property);
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::array_get_by_ref)
		.variable(property)
		.int_const(0);
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::bit_field_const)
		.pointer(property)
		.raw(std::uint8_t{ 1 });
	next().get().op(ex::let).pointer(property).variable(property).op(ex::skip_offset_const).offset(4);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::interface_context).variable(property);
	// A struct constant, an array constant, a map constant
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::struct_const)
		.pointer(klass)
		.raw(std::int32_t{ 8 });
	code.op(ex::float_const).raw(1.0f).op(ex::float_const).raw(2.0f).op(ex::end_struct_const);
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::array_const)
		.pointer(property)
		.raw(std::int32_t{ 2 });
	code.int_const(1).int_const(2).op(ex::end_array_const);
	next().get().op(ex::let).pointer(property).variable(property).op(ex::map_const).pointer(property).pointer(property);
	code.raw(std::int32_t{ 1 }).int_const(1).string("one").op(ex::end_map_const);
	next().get().op(ex::set_array).variable(property).int_const(1).int_const(2).op(ex::end_array);
	next().get().op(ex::set_map).variable(property).raw(std::int32_t{ 1 }).int_const(1).int_const(2).op(ex::end_map);
	// A switch with two cases and a default
	next()
		.get()
		.op(ex::let)
		.pointer(property)
		.variable(property)
		.op(ex::switch_value)
		.raw(std::uint16_t{ 2 })
		.offset(0);
	code.variable(property);
	code.op(ex::false_).offset(0).int_const(10);
	code.op(ex::true_).offset(0).int_const(20);
	code.int_const(30);
	// Calls: final, math, virtual, through a context, a broadcast
	next().get().op(ex::final_function).pointer(function).int_const(1).op(ex::self).end_parms();
	next().get().op(ex::call_math).pointer(function).variable(property).end_parms();
	next().get().op(ex::virtual_function).name(77).end_parms();
	next().get().op(ex::context).op(ex::instance_variable).pointer(property).offset(10).pointer(property);
	code.op(ex::virtual_function).name(78).end_parms();
	next().get().op(ex::call_multicast_delegate).pointer(function).variable(property).int_const(1).end_parms();
	// Delegates
	next().get().op(ex::bind_delegate).name(5).variable(property).op(ex::self);
	next().get().op(ex::add_multicast_delegate).variable(property).op(ex::instance_delegate).name(6);
	// Flow
	next().get().op(ex::assert_).raw(std::uint16_t{ 12 }).raw(std::uint8_t{ 0 }).op(ex::true_);
	next().get().op(ex::nothing_int32).raw(std::int32_t{ 5 });
	next().get().op(ex::wire_tracepoint);
	next().get().op(ex::nothing);
	const std::uint32_t jump_at = code.size();
	next().get().op(ex::jump_if_not).offset(0).op(ex::false_);
	next().get().op(ex::push_execution_flow).offset(0);
	next().get().op(ex::pop_execution_flow_if_not).op(ex::true_);
	next().get().op(ex::pop_execution_flow);
	next().get().op(ex::computed_jump).variable(property);
	const std::uint32_t last = code.size();
	next().get().op(ex::return_).op(ex::nothing);
	next().get().op(ex::end_of_script);
	code.patch(jump_at + 1, last);
	code.patch(jump_at + 7, last);

	const auto decoded = script::decode(code.bytes);
	REQUIRE(decoded);
	std::vector<std::uint32_t> offsets;
	for (const script::Statement& statement : decoded->statements)
	{
		offsets.push_back(statement.offset);
	}
	CHECK(offsets == starts);
	CHECK(decoded->statements.back().end == code.size());
	const script::Statement* branch = decoded->at(jump_at);
	REQUIRE(branch != nullptr);
	CHECK(branch->flow == script::Flow::branch);
	CHECK(branch->target == last);
	CHECK(decoded->at(last)->flow == script::Flow::end);
}

TEST_CASE("a statement's calls say what they call and on what", "[ue][script]")
{
	const void* property = thing(0);
	const UObject* hit = thing(3);
	Code code;
	// this.Stats.Hit(5, Target.Stats.Virtual())
	code.op(ex::context).op(ex::instance_variable).pointer(property).offset(0).pointer(property);
	code.op(ex::final_function).pointer(hit).int_const(5);
	code.op(ex::context).op(ex::context).op(ex::instance_variable).pointer(property).offset(0).pointer(property);
	code.op(ex::instance_variable).pointer(property).offset(0).pointer(property);
	code.op(ex::virtual_function).name(77).end_parms();
	code.end_parms();
	const auto statement = script::statement_at(code.bytes, 0);
	REQUIRE(statement);
	REQUIRE(statement->calls.size() == 2);
	CHECK(statement->calls[0].function == hit);
	CHECK(statement->calls[0].target == script::Target::own_field);
	CHECK(statement->calls[0].first_int == 5);
	CHECK(statement->calls[1].name == FName{ 77, 0 });
	CHECK(statement->calls[1].target == script::Target::other);
	CHECK(statement->end == code.size());

	Code self;
	self.op(ex::local_final_function).pointer(hit).op(ex::int_one).end_parms();
	const auto own = script::statement_at(self.bytes, 0);
	REQUIRE(own);
	REQUIRE(own->calls.size() == 1);
	CHECK(own->calls[0].target == script::Target::self);
	CHECK(own->calls[0].first_int == 1);
}

TEST_CASE("a call through a local variable knows the calls there that left their value in it", "[ue][script]")
{
	const void* builder = thing(0);
	const void* stats = thing(1);
	const void* library = thing(2);
	const UObject* make = thing(3);
	const UObject* deal = thing(4);
	const void* other_builder = thing(5);
	const void* out_builder = thing(6);
	// Builder = Library.Make(this.Stats, 3), as the compiler writes a call with a value: the context's r-value is it
	const auto made = [&](Code& code, const void* into, auto&& first)
	{
		code.op(ex::let_obj).variable(into);
		code.op(ex::context).op(ex::object_const).pointer(library).offset(0).pointer(into);
		code.op(ex::final_function).pointer(make);
		first(code);
		code.int_const(3).end_parms();
	};
	Code code;
	made(code, builder,
		[&](Code& c)
		{
			c.op(ex::instance_variable).pointer(stats);
		});
	// Builder.Deal(), with no value
	code.op(ex::context).variable(builder).offset(0).pointer(nullptr).call(deal);
	// Other = Library.Make(Target.Stats, 3), then Other.Deal() through an out variable's context
	made(code, other_builder,
		[&](Code& c)
		{
			c.op(ex::context).variable(stats).offset(0).pointer(stats).op(ex::instance_variable).pointer(stats);
		});
	code.op(ex::context).op(ex::local_out_variable).pointer(out_builder).offset(0).pointer(nullptr).call(deal);
	code.op(ex::context).variable(other_builder).offset(0).pointer(nullptr).call(deal);
	code.op(ex::local_final_function).pointer(make).op(ex::self).end_parms();
	code.op(ex::end_of_script);
	const auto decoded = script::decode(code.bytes);
	REQUIRE(decoded);
	REQUIRE(decoded->statements.size() == 7);

	const script::Call& own_make = decoded->statements[0].calls.at(0);
	CHECK(own_make.function == make);
	CHECK(own_make.target == script::Target::other);
	CHECK(own_make.first_own);
	CHECK(own_make.result == builder);
	CHECK(own_make.context == nullptr);
	const script::Call& own_deal = decoded->statements[1].calls.at(0);
	CHECK(own_deal.function == deal);
	CHECK(own_deal.context == builder);
	CHECK(own_deal.result == nullptr);
	REQUIRE(decoded->sources(own_deal).size() == 1);
	CHECK(decoded->sources(own_deal)[0] == own_make);
	CHECK(decoded->sources(own_make).empty());

	const script::Call& other_make = decoded->statements[2].calls.at(0);
	CHECK_FALSE(other_make.first_own); // a context on another variable
	CHECK(other_make.result == other_builder);
	CHECK(decoded->statements[3].calls.at(0).context == out_builder);
	CHECK(decoded->sources(decoded->statements[3].calls.at(0)).empty()); // nothing here leaves a value in it
	REQUIRE(decoded->sources(decoded->statements[4].calls.at(0)).size() == 1);
	CHECK(decoded->sources(decoded->statements[4].calls.at(0))[0] == other_make);
	CHECK(decoded->statements[5].calls.at(0).first_own); // `self` first
	CHECK(decoded->statements[5].calls.at(0).result == nullptr); // no context
}

TEST_CASE("a walk's rules see the function a call is written in", "[ue][script]")
{
	const void* builder = thing(0);
	const void* stats = thing(1);
	const void* library = thing(2);
	const UObject* make = thing(3);
	const UObject* deal = thing(4);
	const UObject* graph = thing(6);
	// A deal is found unless every call that made its builder made it for the running object's own variable
	const script::Rules rules{ .found =
								   [&](const script::Call& call, const script::Decoded& in)
							   {
								   const auto sources = in.sources(call);
								   const bool own = !sources.empty()
													&& std::ranges::all_of(sources,
														[&](const script::Call& source)
														{
															return source.function == make && source.first_own;
														});
								   return call.function == deal && !own;
							   },
		.follow = [](const script::Call&) -> const UObject*
		{
			return nullptr;
		} };

	Code ubergraph;
	std::map<const char*, std::uint32_t> at;
	const auto deal_made_for = [&](const char* entry, auto&& first)
	{
		at[entry] = ubergraph.size();
		ubergraph.op(ex::let_obj).variable(builder);
		ubergraph.op(ex::context).op(ex::object_const).pointer(library).offset(0).pointer(builder);
		ubergraph.op(ex::final_function).pointer(make);
		first(ubergraph);
		ubergraph.end_parms();
		ubergraph.op(ex::context).variable(builder).offset(0).pointer(nullptr).call(deal);
		ubergraph.op(ex::return_).op(ex::nothing);
	};
	deal_made_for("own",
		[&](Code& c)
		{
			c.op(ex::instance_variable).pointer(stats);
		});
	ubergraph.op(ex::end_of_script);

	Functions functions{ .code = { { graph, &ubergraph } }, .ubergraph = graph, .identities = {} };
	script::Library own_library(functions.source());
	script::Walk own_walk(own_library, rules);
	const auto own = own_walk.reaches(graph, at["own"]);
	REQUIRE(own);
	CHECK_FALSE(*own);

	// The same variable also made for another object's: some run of the deal may hit it
	ubergraph.bytes.pop_back();
	deal_made_for("other",
		[&](Code& c)
		{
			c.op(ex::context).variable(stats).offset(0).pointer(stats).op(ex::instance_variable).pointer(stats);
		});
	ubergraph.op(ex::end_of_script);
	script::Library mixed_library(functions.source());
	script::Walk mixed_walk(mixed_library, rules);
	const auto mixed = mixed_walk.reaches(graph, at["own"]);
	REQUIRE(mixed);
	CHECK(*mixed);
}

TEST_CASE("an ubergraph's latent resumes are the linkages of its latent action infos", "[ue][script]")
{
	const UObject* delay = thing(3);
	const UObject* latent_info = thing(4);
	const UObject* other_struct = thing(5);
	// Delay(LatentActionInfo{linkage, uuid, n'ExecuteUbergraph', self}), as the compiler writes a latent node: a
	// linkage that resumes an entry is a code offset (EX_SkipOffsetConst), one that resumes nothing an integer
	const auto latent = [&](Code& code, const UObject* structure, std::int32_t linkage)
	{
		code.op(ex::final_function).pointer(delay).op(ex::float_const).raw(0.2f);
		code.op(ex::struct_const).pointer(structure).raw(std::int32_t{ 24 });
		if (linkage >= 0)
		{
			code.op(ex::skip_offset_const).raw(static_cast<std::uint32_t>(linkage));
		}
		else
		{
			code.int_const(linkage);
		}
		code.int_const(633487169).op(ex::name_const).name(9).op(ex::self);
		code.op(ex::end_struct_const).end_parms();
	};
	Code code;
	latent(code, latent_info, 16221);
	latent(code, latent_info, 3839);
	latent(code, other_struct, 120); // another struct whose first member is a code offset
	latent(code, latent_info, -1); // WaitForLatentAction's: resumes nothing
	latent(code, latent_info, 16221); // two latent actions resuming at one entry
	code.op(ex::end_of_script);
	const auto decoded = script::decode(code.bytes);
	REQUIRE(decoded);
	REQUIRE(decoded->statements.size() == 6);
	REQUIRE(decoded->statements[0].structs.size() == 1);
	CHECK(decoded->statements[0].structs[0] == script::StructConst{ latent_info, 16221 });
	CHECK(decoded->statements[0].calls.size() == 1);
	const auto resumes = script::latent_resumes(*decoded,
		[&](const UObject* structure)
		{
			return structure == latent_info;
		});
	CHECK(resumes == std::set<std::uint32_t>{ 3839, 16221 });
}

TEST_CASE("a function that does not decode exactly to its end is refused", "[ue][script]")
{
	const void* property = thing(0);
	SECTION("an unknown token")
	{
		Code code;
		code.op(0x03);
		CHECK_FALSE(script::decode(code.bytes));
	}
	SECTION("cut short")
	{
		Code code;
		code.op(ex::let).pointer(property).variable(property);
		CHECK_FALSE(script::decode(code.bytes));
	}
	SECTION("a jump into a statement")
	{
		Code code;
		code.op(ex::jump).offset(7).op(ex::let_bool).variable(property).op(ex::true_).op(ex::end_of_script);
		CHECK_FALSE(script::decode(code.bytes));
		code.patch(1, 5);
		CHECK(script::decode(code.bytes));
	}
}

TEST_CASE("a walk finds a call down every branch and followed call, and past a latent call as the engine goes on",
	"[ue][script]")
{
	const UObject* hit = thing(3);
	const UObject* delay = thing(4);
	const UObject* latent = thing(5);
	const UObject* graph = thing(6);
	const UObject* helper = thing(7);
	const UObject* stranger = thing(8);
	const UObject* ping = thing(9);
	const UObject* pong = thing(10);

	Code ubergraph;
	std::map<const char*, std::uint32_t> at;
	at["hit"] = ubergraph.size();
	ubergraph.call(hit).op(ex::return_).op(ex::nothing);
	// A latent call returns at once, and the compiler ends the thread after it: the hit is the resume's own entry
	at["waits"] = ubergraph.size();
	ubergraph.latent_call(delay, latent).op(ex::pop_execution_flow);
	// A sequence's first output delays, its second hits at once
	at["sequence"] = ubergraph.size();
	ubergraph.op(ex::push_execution_flow).offset(at["hit"]).latent_call(delay, latent).op(ex::pop_execution_flow);
	at["stack"] = ubergraph.size();
	ubergraph.op(ex::push_execution_flow).offset(at["hit"]).op(ex::pop_execution_flow);
	at["branch"] = ubergraph.size();
	ubergraph.op(ex::jump_if_not).offset(at["hit"]).op(ex::false_).op(ex::return_).op(ex::nothing);
	at["helper"] = ubergraph.size();
	ubergraph.call(helper).op(ex::return_).op(ex::nothing);
	at["entry"] = ubergraph.size();
	ubergraph.op(ex::local_final_function).pointer(graph).int_const(static_cast<std::int32_t>(at["hit"])).end_parms();
	ubergraph.op(ex::return_).op(ex::nothing);
	at["stranger"] = ubergraph.size();
	ubergraph.call(stranger).op(ex::return_).op(ex::nothing);
	at["cycle"] = ubergraph.size();
	ubergraph.call(ping).op(ex::return_).op(ex::nothing);
	at["nothing"] = ubergraph.size();
	ubergraph.op(ex::return_).op(ex::nothing);
	ubergraph.op(ex::end_of_script);

	Code helping;
	helping.call(hit).op(ex::return_).op(ex::nothing).op(ex::end_of_script);
	Code pinging;
	pinging.call(pong).op(ex::return_).op(ex::nothing).op(ex::end_of_script);
	Code ponging;
	ponging.call(ping).op(ex::return_).op(ex::nothing).op(ex::end_of_script);

	// The stranger is not one of them: its calls are not followed
	Functions functions{ .code
						 = { { graph, &ubergraph }, { helper, &helping }, { ping, &pinging }, { pong, &ponging } },
		.ubergraph = graph,
		.identities = {} };
	script::Library library(functions.source());
	script::Walk walk(library, functions.rules(hit));

	const auto reaches = [&](const char* entry)
	{
		const auto result = walk.reaches(graph, at[entry]);
		REQUIRE(result);
		return *result;
	};
	CHECK(reaches("hit"));
	CHECK_FALSE(reaches("waits"));
	CHECK(reaches("sequence"));
	CHECK(reaches("stack"));
	CHECK(reaches("branch"));
	CHECK(reaches("helper"));
	CHECK(reaches("entry"));
	CHECK_FALSE(reaches("stranger")); // not followed
	CHECK_FALSE(reaches("cycle"));
	CHECK_FALSE(reaches("nothing"));
	CHECK(walk.unreadable().empty());
	CHECK_FALSE(walk.reaches(graph, at["hit"] + 1)); // not an entry
}

TEST_CASE("a miss that leaned on a walk still in progress is not kept for the next walk", "[ue][script]")
{
	const UObject* hit = thing(3);
	const UObject* graph = thing(6);
	const UObject* helper = thing(7);

	// The helper enters the ubergraph at "hits", whose flow calls the helper, then hits
	Code ubergraph;
	std::map<const char*, std::uint32_t> at;
	at["through"] = ubergraph.size();
	ubergraph.call(helper).op(ex::return_).op(ex::nothing);
	at["hits"] = ubergraph.size();
	ubergraph.call(helper).call(hit).op(ex::return_).op(ex::nothing);
	ubergraph.op(ex::end_of_script);
	Code helping;
	helping.op(ex::local_final_function).pointer(graph).int_const(static_cast<std::int32_t>(at["hits"])).end_parms();
	helping.op(ex::return_).op(ex::nothing).op(ex::end_of_script);

	Functions functions{
		.code = { { graph, &ubergraph }, { helper, &helping } }, .ubergraph = graph, .identities = {}
	};
	script::Library library(functions.source());
	script::Walk walk(library, functions.rules(hit));
	const auto reaches = [&](const UObject* function, std::uint32_t entry)
	{
		const auto result = walk.reaches(function, entry);
		REQUIRE(result);
		return *result;
	};
	CHECK(reaches(graph, at["hits"]));
	// Inside that walk the helper reached nothing, as its way back into "hits" was in progress: that is not kept
	CHECK(reaches(graph, at["through"]));
	CHECK(reaches(helper, 0));
}

TEST_CASE("a followed function with no code, a native one, reaches nothing and is not unreadable", "[ue][script]")
{
	const UObject* hit = thing(3);
	const UObject* function = thing(6);
	const UObject* native = thing(7);
	Code calling;
	std::map<const char*, std::uint32_t> at;
	at["native"] = calling.size();
	calling.call(native).op(ex::return_).op(ex::nothing);
	at["then hit"] = calling.size();
	calling.call(native).call(hit).op(ex::return_).op(ex::nothing).op(ex::end_of_script);
	const Code empty;

	Functions functions{
		.code = { { function, &calling }, { native, &empty } }, .ubergraph = function, .identities = {}
	};
	script::Library library(functions.source());
	script::Walk walk(library, functions.rules(hit));
	const auto reaches = [&](const char* entry)
	{
		const auto result = walk.reaches(function, at[entry]);
		REQUIRE(result);
		return *result;
	};
	CHECK_FALSE(reaches("native"));
	CHECK(reaches("then hit"));
	CHECK(walk.unreadable().empty());
}

TEST_CASE("a function another takes the address of is decoded and walked again", "[ue][script]")
{
	const UObject* hit = thing(3);
	const UObject* function = thing(6);
	Code first;
	first.op(ex::return_).op(ex::nothing).op(ex::end_of_script);
	Code second;
	second.call(hit).op(ex::return_).op(ex::nothing).op(ex::end_of_script);

	Functions functions{ .code = { { function, &first } }, .ubergraph = nullptr, .identities = { { function, 1 } } };
	script::Library library(functions.source());
	script::Walk walk(library, functions.rules(hit));
	const auto reaches = [&]
	{
		const auto result = walk.reaches(function, 0);
		REQUIRE(result);
		return *result;
	};
	CHECK_FALSE(reaches());
	// The same function: decoded once, its answer kept
	functions.code[function] = &second;
	CHECK_FALSE(reaches());
	CHECK((*library.decoded(function))->statements.size() == 2);
	// Another one at its address
	functions.identities[function] = 2;
	CHECK(reaches());
	CHECK((*library.decoded(function))->statements.size() == 3);
}
