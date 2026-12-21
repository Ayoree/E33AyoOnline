#include <e33/ue/script.hpp>

#include <e33/ue/layout.hpp>
#include <e33/ue/reflection.hpp>

#include "mem.hpp"

#include <algorithm>
#include <cstring>
#include <format>

namespace e33::ue::script
{

namespace
{

// EExprToken (UE 5.4, Script.h)
namespace token
{
inline constexpr std::uint8_t local_variable = 0x00;
inline constexpr std::uint8_t instance_variable = 0x01;
inline constexpr std::uint8_t default_variable = 0x02;
inline constexpr std::uint8_t return_ = 0x04;
inline constexpr std::uint8_t jump = 0x06;
inline constexpr std::uint8_t jump_if_not = 0x07;
inline constexpr std::uint8_t assert_ = 0x09;
inline constexpr std::uint8_t nothing = 0x0B;
inline constexpr std::uint8_t nothing_int32 = 0x0C;
inline constexpr std::uint8_t let = 0x0F;
inline constexpr std::uint8_t bit_field_const = 0x11;
inline constexpr std::uint8_t class_context = 0x12;
inline constexpr std::uint8_t meta_cast = 0x13;
inline constexpr std::uint8_t let_bool = 0x14;
inline constexpr std::uint8_t end_parm_value = 0x15;
inline constexpr std::uint8_t end_function_parms = 0x16;
inline constexpr std::uint8_t self = 0x17;
inline constexpr std::uint8_t skip = 0x18;
inline constexpr std::uint8_t context = 0x19;
inline constexpr std::uint8_t context_fail_silent = 0x1A;
inline constexpr std::uint8_t virtual_function = 0x1B;
inline constexpr std::uint8_t final_function = 0x1C;
inline constexpr std::uint8_t int_const = 0x1D;
inline constexpr std::uint8_t float_const = 0x1E;
inline constexpr std::uint8_t string_const = 0x1F;
inline constexpr std::uint8_t object_const = 0x20;
inline constexpr std::uint8_t name_const = 0x21;
inline constexpr std::uint8_t rotation_const = 0x22;
inline constexpr std::uint8_t vector_const = 0x23;
inline constexpr std::uint8_t byte_const = 0x24;
inline constexpr std::uint8_t int_zero = 0x25;
inline constexpr std::uint8_t int_one = 0x26;
inline constexpr std::uint8_t true_ = 0x27;
inline constexpr std::uint8_t false_ = 0x28;
inline constexpr std::uint8_t text_const = 0x29;
inline constexpr std::uint8_t no_object = 0x2A;
inline constexpr std::uint8_t transform_const = 0x2B;
inline constexpr std::uint8_t int_const_byte = 0x2C;
inline constexpr std::uint8_t no_interface = 0x2D;
inline constexpr std::uint8_t dynamic_cast_ = 0x2E;
inline constexpr std::uint8_t struct_const = 0x2F;
inline constexpr std::uint8_t end_struct_const = 0x30;
inline constexpr std::uint8_t set_array = 0x31;
inline constexpr std::uint8_t end_array = 0x32;
inline constexpr std::uint8_t property_const = 0x33;
inline constexpr std::uint8_t unicode_string_const = 0x34;
inline constexpr std::uint8_t int64_const = 0x35;
inline constexpr std::uint8_t uint64_const = 0x36;
inline constexpr std::uint8_t double_const = 0x37;
inline constexpr std::uint8_t cast = 0x38;
inline constexpr std::uint8_t set_set = 0x39;
inline constexpr std::uint8_t end_set = 0x3A;
inline constexpr std::uint8_t set_map = 0x3B;
inline constexpr std::uint8_t end_map = 0x3C;
inline constexpr std::uint8_t set_const = 0x3D;
inline constexpr std::uint8_t end_set_const = 0x3E;
inline constexpr std::uint8_t map_const = 0x3F;
inline constexpr std::uint8_t end_map_const = 0x40;
inline constexpr std::uint8_t vector3f_const = 0x41;
inline constexpr std::uint8_t struct_member_context = 0x42;
inline constexpr std::uint8_t let_multicast_delegate = 0x43;
inline constexpr std::uint8_t let_delegate = 0x44;
inline constexpr std::uint8_t local_virtual_function = 0x45;
inline constexpr std::uint8_t local_final_function = 0x46;
inline constexpr std::uint8_t local_out_variable = 0x48;
inline constexpr std::uint8_t deprecated_op4a = 0x4A;
inline constexpr std::uint8_t instance_delegate = 0x4B;
inline constexpr std::uint8_t push_execution_flow = 0x4C;
inline constexpr std::uint8_t pop_execution_flow = 0x4D;
inline constexpr std::uint8_t computed_jump = 0x4E;
inline constexpr std::uint8_t pop_execution_flow_if_not = 0x4F;
inline constexpr std::uint8_t breakpoint = 0x50;
inline constexpr std::uint8_t interface_context = 0x51;
inline constexpr std::uint8_t obj_to_interface_cast = 0x52;
inline constexpr std::uint8_t end_of_script = 0x53;
inline constexpr std::uint8_t cross_interface_cast = 0x54;
inline constexpr std::uint8_t interface_to_obj_cast = 0x55;
inline constexpr std::uint8_t wire_tracepoint = 0x5A;
inline constexpr std::uint8_t skip_offset_const = 0x5B;
inline constexpr std::uint8_t add_multicast_delegate = 0x5C;
inline constexpr std::uint8_t clear_multicast_delegate = 0x5D;
inline constexpr std::uint8_t tracepoint = 0x5E;
inline constexpr std::uint8_t let_obj = 0x5F;
inline constexpr std::uint8_t let_weak_obj_ptr = 0x60;
inline constexpr std::uint8_t bind_delegate = 0x61;
inline constexpr std::uint8_t remove_multicast_delegate = 0x62;
inline constexpr std::uint8_t call_multicast_delegate = 0x63;
inline constexpr std::uint8_t let_value_on_persistent_frame = 0x64;
inline constexpr std::uint8_t array_const = 0x65;
inline constexpr std::uint8_t end_array_const = 0x66;
inline constexpr std::uint8_t soft_object_const = 0x67;
inline constexpr std::uint8_t call_math = 0x68;
inline constexpr std::uint8_t switch_value = 0x69;
inline constexpr std::uint8_t array_get_by_ref = 0x6B;
inline constexpr std::uint8_t class_sparse_data_variable = 0x6C;
inline constexpr std::uint8_t field_path_const = 0x6D;
} // namespace token

// The in-memory operand sizes
constexpr std::uint32_t pointer_size = 8;
constexpr std::uint32_t name_size = 12; // FScriptName: ComparisonIndex, DisplayIndex, Number
constexpr std::uint32_t skip_size = 4; // CodeSkipSizeType
constexpr std::uint32_t real_size = 8; // FVector::FReal

// EBlueprintTextLiteralType
constexpr std::uint8_t text_empty = 0;
constexpr std::uint8_t text_localized = 1;
constexpr std::uint8_t text_invariant = 2;
constexpr std::uint8_t text_literal_string = 3;
constexpr std::uint8_t text_string_table_entry = 4;

constexpr std::size_t max_expression_depth = 256;

// What a context tells the call written right in it
struct Through
{
	const void* object = nullptr; // the local variable it runs on
	const void* result = nullptr; // the r-value property: where its value goes
};

class Parser
{
public:
	Parser(std::span<const std::byte> code, std::uint32_t at, Statement& out) noexcept
		: m_code(code), m_at(at), m_out(out)
	{}

	[[nodiscard]] std::uint32_t at() const noexcept
	{
		return m_at;
	}
	[[nodiscard]] const std::string& error() const noexcept
	{
		return m_error;
	}

	// One expression; `target` is where a call written right here runs, `through` what its context says of it.
	bool expression(Target target, std::size_t depth = 0, Through through = {})
	{
		if (depth > max_expression_depth)
		{
			return fail("expressions nested too deep");
		}
		std::uint8_t op = 0;
		if (!u8(op))
		{
			return false;
		}
		const std::size_t next = depth + 1;
		switch (op)
		{
			case token::local_variable:
			case token::instance_variable:
			case token::default_variable:
			case token::local_out_variable:
			case token::class_sparse_data_variable:
			case token::property_const:
				return advance(pointer_size);
			case token::return_:
			case token::computed_jump:
			case token::interface_context:
			case token::soft_object_const:
			case token::field_path_const:
			case token::pop_execution_flow_if_not:
			case token::clear_multicast_delegate:
				return expression(Target::self, next);
			case token::jump:
			case token::push_execution_flow:
			case token::skip_offset_const:
				return advance(skip_size);
			case token::jump_if_not:
			case token::skip:
				return advance(skip_size) && expression(Target::self, next);
			case token::assert_:
				return advance(2 + 1) && expression(Target::self, next);
			case token::nothing:
			case token::end_of_script:
			case token::end_function_parms:
			case token::end_struct_const:
			case token::end_array:
			case token::end_array_const:
			case token::end_set:
			case token::end_map:
			case token::end_set_const:
			case token::end_map_const:
			case token::int_zero:
			case token::int_one:
			case token::true_:
			case token::false_:
			case token::no_object:
			case token::no_interface:
			case token::self:
			case token::end_parm_value:
			case token::pop_execution_flow:
			case token::deprecated_op4a:
			case token::tracepoint:
			case token::wire_tracepoint:
			case token::breakpoint:
				return true;
			case token::nothing_int32:
			case token::int_const:
			case token::float_const:
				return advance(4);
			case token::int64_const:
			case token::uint64_const:
			case token::double_const:
				return advance(8);
			case token::byte_const:
			case token::int_const_byte:
				return advance(1);
			case token::object_const:
				return advance(pointer_size);
			case token::name_const:
			case token::instance_delegate:
				return advance(name_size);
			case token::rotation_const:
			case token::vector_const:
				return advance(3 * real_size);
			case token::vector3f_const:
				return advance(3 * 4);
			case token::transform_const:
				return advance(10 * real_size);
			case token::bit_field_const:
				return advance(pointer_size + 1);
			case token::let:
				return advance(pointer_size) && expression(Target::self, next) && expression(Target::self, next);
			case token::let_obj:
			case token::let_weak_obj_ptr:
			case token::let_bool:
			case token::let_delegate:
			case token::let_multicast_delegate:
			case token::add_multicast_delegate:
			case token::remove_multicast_delegate:
			case token::array_get_by_ref:
				return expression(Target::self, next) && expression(Target::self, next);
			case token::let_value_on_persistent_frame:
			case token::struct_member_context:
			case token::meta_cast:
			case token::dynamic_cast_:
			case token::obj_to_interface_cast:
			case token::cross_interface_cast:
			case token::interface_to_obj_cast:
				return advance(pointer_size) && expression(Target::self, next);
			case token::cast:
				return advance(1) && expression(Target::self, next);
			case token::string_const:
				return string(1);
			case token::unicode_string_const:
				return string(2);
			case token::text_const:
				return text(next);
			case token::final_function:
			case token::local_final_function:
			case token::call_math:
			{
				const void* function = nullptr;
				if (!pointer(function))
				{
					return false;
				}
				return arguments(Call{ static_cast<const UObject*>(function), std::nullopt, target, std::nullopt, false,
									 through.object, through.result },
					next);
			}
			case token::virtual_function:
			case token::local_virtual_function:
			{
				FName name;
				if (!script_name(name))
				{
					return false;
				}
				return arguments(
					Call{ nullptr, name, target, std::nullopt, false, through.object, through.result }, next);
			}
			case token::call_multicast_delegate:
				// A broadcast: who it reaches is bound at run time
				return advance(pointer_size) && expression(Target::self, next)
					   && until(token::end_function_parms, next);
			case token::class_context:
			case token::context:
			case token::context_fail_silent:
			{
				std::uint8_t object = 0;
				if (!peek(object))
				{
					return false;
				}
				Through through;
				if ((object == token::local_variable || object == token::local_out_variable)
					&& m_code.size() - m_at >= 1 + pointer_size)
				{
					std::memcpy(&through.object, m_code.data() + m_at + 1, pointer_size);
				}
				if (!expression(Target::self, next))
				{
					return false;
				}
				const Target on
					= object == token::self || object == token::instance_variable ? Target::own_field : Target::other;
				return advance(skip_size) && pointer(through.result) && expression(on, next, through);
			}
			case token::bind_delegate:
				return advance(name_size) && expression(Target::self, next) && expression(Target::self, next);
			case token::struct_const:
			{
				const void* structure = nullptr;
				std::uint8_t first = 0;
				if (!pointer(structure) || !advance(4) || !peek(first))
				{
					return false;
				}
				StructConst constant{ static_cast<const UObject*>(structure), std::nullopt };
				// The compiler writes a latent action's resume linkage as a code offset
				if ((first == token::int_const || first == token::skip_offset_const) && m_code.size() - m_at >= 5)
				{
					std::int32_t value = 0;
					std::memcpy(&value, m_code.data() + m_at + 1, sizeof(value));
					constant.first_int = value;
				}
				m_out.structs.push_back(constant);
				return until(token::end_struct_const, next);
			}
			case token::set_array:
				return expression(Target::self, next) && until(token::end_array, next);
			case token::set_set:
				return expression(Target::self, next) && advance(4) && until(token::end_set, next);
			case token::set_map:
				return expression(Target::self, next) && advance(4) && until(token::end_map, next);
			case token::array_const:
				return advance(pointer_size + 4) && until(token::end_array_const, next);
			case token::set_const:
				return advance(pointer_size + 4) && until(token::end_set_const, next);
			case token::map_const:
				return advance(2 * pointer_size + 4) && until(token::end_map_const, next);
			case token::switch_value:
			{
				std::uint16_t cases = 0;
				if (!u16(cases) || !advance(skip_size) || !expression(Target::self, next))
				{
					return false;
				}
				for (std::uint16_t i = 0; i < cases; ++i)
				{
					if (!expression(Target::self, next) || !advance(skip_size) || !expression(Target::self, next))
					{
						return false;
					}
				}
				return expression(Target::self, next);
			}
			default:
				return fail(std::format("token 0x{:02X}", op));
		}
	}

private:
	bool fail(std::string why)
	{
		if (m_error.empty())
		{
			m_error = std::format("{} at {}", why, m_at);
		}
		return false;
	}
	bool advance(std::uint32_t count)
	{
		if (m_code.size() - m_at < count)
		{
			return fail("the code ends");
		}
		m_at += count;
		return true;
	}
	template<typename T> bool read(T& value)
	{
		if (m_code.size() - m_at < sizeof(T))
		{
			return fail("the code ends");
		}
		std::memcpy(&value, m_code.data() + m_at, sizeof(T));
		m_at += static_cast<std::uint32_t>(sizeof(T));
		return true;
	}
	bool u8(std::uint8_t& value)
	{
		return read(value);
	}
	bool u16(std::uint16_t& value)
	{
		return read(value);
	}
	bool pointer(const void*& value)
	{
		return read(value);
	}
	bool peek(std::uint8_t& value)
	{
		if (m_at >= m_code.size())
		{
			return fail("the code ends");
		}
		value = std::to_integer<std::uint8_t>(m_code[m_at]);
		return true;
	}
	bool script_name(FName& name)
	{
		std::uint32_t comparison = 0;
		std::uint32_t display = 0;
		std::uint32_t number = 0;
		if (!read(comparison) || !read(display) || !read(number))
		{
			return false;
		}
		name = FName{ static_cast<std::int32_t>(comparison), static_cast<std::int32_t>(number) };
		return true;
	}
	// A string of `width`-byte characters ending with a zero one
	bool string(std::uint32_t width)
	{
		for (;;)
		{
			if (m_code.size() - m_at < width)
			{
				return fail("a string runs past the code");
			}
			bool zero = true;
			for (std::uint32_t i = 0; i < width; ++i)
			{
				zero = zero && m_code[m_at + i] == std::byte{ 0 };
			}
			m_at += width;
			if (zero)
			{
				return true;
			}
		}
	}
	bool text(std::size_t depth)
	{
		std::uint8_t kind = 0;
		if (!u8(kind))
		{
			return false;
		}
		switch (kind)
		{
			case text_empty:
				return true;
			case text_localized:
				return expression(Target::self, depth) && expression(Target::self, depth)
					   && expression(Target::self, depth);
			case text_invariant:
			case text_literal_string:
				return expression(Target::self, depth);
			case text_string_table_entry:
				return advance(pointer_size) && expression(Target::self, depth) && expression(Target::self, depth);
			default:
				return fail(std::format("text literal type {}", kind));
		}
	}
	// Expressions up to and with the token that ends them
	bool until(std::uint8_t end, std::size_t depth)
	{
		for (;;)
		{
			std::uint8_t op = 0;
			if (!peek(op))
			{
				return false;
			}
			if (op == end)
			{
				++m_at;
				return true;
			}
			if (!expression(Target::self, depth))
			{
				return false;
			}
		}
	}
	// A call's arguments, run in the calling function's context; the call is recorded before the calls in them
	bool arguments(Call call, std::size_t depth)
	{
		std::uint8_t first = 0;
		if (!peek(first))
		{
			return false;
		}
		if (first == token::int_const && m_code.size() - m_at >= 5)
		{
			std::int32_t value = 0;
			std::memcpy(&value, m_code.data() + m_at + 1, sizeof(value));
			call.first_int = value;
		}
		else if (first == token::int_zero || first == token::int_one)
		{
			call.first_int = first == token::int_one ? 1 : 0;
		}
		call.first_own = first == token::self || first == token::instance_variable;
		m_out.calls.push_back(call);
		return until(token::end_function_parms, depth);
	}

	std::span<const std::byte> m_code;
	std::uint32_t m_at = 0;
	Statement& m_out;
	std::string m_error;
};

Flow flow_of(std::uint8_t op) noexcept
{
	switch (op)
	{
		case token::jump:
			return Flow::jump;
		case token::jump_if_not:
			return Flow::branch;
		case token::push_execution_flow:
			return Flow::push;
		case token::pop_execution_flow:
			return Flow::pop;
		case token::pop_execution_flow_if_not:
			return Flow::pop_if_not;
		case token::return_:
		case token::end_of_script:
		case token::computed_jump:
			return Flow::end;
		default:
			return Flow::next;
	}
}

} // namespace

std::expected<Statement, std::string> statement_at(std::span<const std::byte> code, std::uint32_t offset)
{
	if (offset >= code.size())
	{
		return std::unexpected(std::format("no statement at {}", offset));
	}
	Statement statement;
	statement.offset = offset;
	statement.token = std::to_integer<std::uint8_t>(code[offset]);
	statement.flow = flow_of(statement.token);
	if (statement.flow == Flow::jump || statement.flow == Flow::branch || statement.flow == Flow::push)
	{
		if (code.size() - offset < 1 + skip_size)
		{
			return std::unexpected(std::format("the code ends at {}", offset));
		}
		std::memcpy(&statement.target, code.data() + offset + 1, sizeof(statement.target));
	}
	Parser parser(code, offset, statement);
	if (!parser.expression(Target::self))
	{
		return std::unexpected(parser.error());
	}
	statement.end = parser.at();
	return statement;
}

std::expected<Decoded, std::string> decode(std::span<const std::byte> code)
{
	Decoded decoded;
	std::uint32_t at = 0;
	while (at < code.size())
	{
		auto statement = statement_at(code, at);
		if (!statement)
		{
			return std::unexpected(statement.error());
		}
		at = statement->end;
		decoded.index.emplace(statement->offset, decoded.statements.size());
		decoded.statements.push_back(std::move(*statement));
	}
	for (const Statement& statement : decoded.statements)
	{
		const bool targets
			= statement.flow == Flow::jump || statement.flow == Flow::branch || statement.flow == Flow::push;
		if (targets && !decoded.index.contains(statement.target))
		{
			return std::unexpected(
				std::format("the jump at {} lands off a statement, at {}", statement.offset, statement.target));
		}
		for (const Call& call : statement.calls)
		{
			if (call.result != nullptr)
			{
				decoded.results[call.result].push_back(call);
			}
		}
	}
	return decoded;
}

std::set<std::uint32_t> latent_resumes(
	const Decoded& decoded, const std::function<bool(const UObject* structure)>& latent_info)
{
	std::set<std::uint32_t> entries;
	for (const Statement& statement : decoded.statements)
	{
		for (const StructConst& constant : statement.structs)
		{
			if (constant.first_int && *constant.first_int >= 0 && latent_info(constant.structure))
			{
				entries.insert(static_cast<std::uint32_t>(*constant.first_int));
			}
		}
	}
	return entries;
}

Source engine_source()
{
	return {
		.code =
			[](const UObject* function)
		{
			const auto* data = static_cast<const std::byte*>(mem::ptr(function, layout::ustruct::script));
			const auto count = mem::read<std::int32_t>(function, layout::ustruct::script + 8);
			return data != nullptr && count > 0 ? std::span(data, static_cast<std::size_t>(count))
												: std::span<const std::byte>();
		},
		.ubergraph =
			[](const UObject* function)
		{
			return (reflection::function_flags(function) & layout::func_ubergraph) != 0;
		},
		.identity =
			[](const UObject* function)
		{
			return Weak::from(const_cast<UObject*>(function)).pack();
		},
	};
}

Library::Library(Source source) : m_source(std::move(source))
{}

std::expected<const Decoded*, std::string> Library::decoded(const UObject* function)
{
	const std::uint64_t identity = m_source.identity(function);
	auto found = m_decoded.find(function);
	if (found == m_decoded.end() || found->second.identity != identity)
	{
		found = m_decoded.insert_or_assign(function, Entry{ identity, decode(m_source.code(function)) }).first;
	}
	if (!found->second.decoded)
	{
		return std::unexpected(found->second.decoded.error());
	}
	return &*found->second.decoded;
}

Walk::Walk(Library& library, Rules rules) : m_library(library), m_rules(std::move(rules))
{}

std::expected<bool, std::string> Walk::reaches(const UObject* function, std::uint32_t entry)
{
	return visit(function, entry).result;
}

Walk::Visit Walk::visit(const UObject* function, std::uint32_t entry)
{
	const Key key(function, entry);
	if (const auto open = m_open.find(key); open != m_open.end())
	{
		return { false, open->second }; // a cycle adds nothing, for now
	}
	const std::uint64_t identity = m_library.identity(function);
	if (const auto known = m_memo.find(key); known != m_memo.end() && known->second.identity == identity)
	{
		return { known->second.result };
	}
	const auto decoded = m_library.decoded(function);
	if (!decoded)
	{
		m_memo.insert_or_assign(key, Known{ identity, std::unexpected(decoded.error()) });
		return { std::unexpected(decoded.error()) };
	}
	if ((*decoded)->statements.empty())
	{
		m_memo.insert_or_assign(key, Known{ identity, false });
		return { false };
	}
	const std::size_t depth = m_open.size();
	m_open.emplace(key, depth);
	std::size_t leaned = none;

	struct State
	{
		std::uint32_t at = 0;
		std::vector<std::uint32_t> stack;
	};
	std::vector<State> work{ State{ entry, {} } };
	std::set<std::pair<std::uint32_t, std::vector<std::uint32_t>>> seen;
	const auto result = [&](std::expected<bool, std::string> value) -> Visit
	{
		m_open.erase(key);
		// A miss that leaned on a walk still in progress further up holds only until that one ends
		if (value && !*value && leaned < depth)
		{
			return { std::move(value), leaned };
		}
		m_memo.insert_or_assign(key, Known{ identity, value });
		return { std::move(value) };
	};
	while (!work.empty())
	{
		State state = std::move(work.back());
		work.pop_back();
		for (bool going = true; going;)
		{
			if (!seen.emplace(state.at, state.stack).second)
			{
				break;
			}
			if (seen.size() > max_states)
			{
				return result(std::unexpected(std::string("the flow has too many paths")));
			}
			const Statement* statement = (*decoded)->at(state.at);
			if (statement == nullptr)
			{
				return result(std::unexpected(std::format("no statement at {}", state.at)));
			}
			for (const Call& call : statement->calls)
			{
				if (m_rules.found(call, **decoded))
				{
					return result(true);
				}
				const UObject* into = m_rules.follow(call);
				if (into == nullptr)
				{
					continue;
				}
				const bool ubergraph = m_library.ubergraph(into);
				if (ubergraph && !call.first_int)
				{
					continue;
				}
				const Visit inner = visit(into, ubergraph ? static_cast<std::uint32_t>(*call.first_int) : 0);
				leaned = std::min(leaned, inner.open);
				if (!inner.result)
				{
					m_unreadable.emplace(into, inner.result.error());
				}
				else if (*inner.result)
				{
					return result(true);
				}
			}
			switch (statement->flow)
			{
				case Flow::next:
					state.at = statement->end;
					break;
				case Flow::jump:
					state.at = statement->target;
					break;
				case Flow::branch:
					work.push_back(State{ statement->target, state.stack });
					state.at = statement->end;
					break;
				case Flow::push:
					state.stack.push_back(statement->target);
					state.at = statement->end;
					break;
				case Flow::pop:
					if (state.stack.empty())
					{
						going = false;
						break;
					}
					state.at = state.stack.back();
					state.stack.pop_back();
					break;
				case Flow::pop_if_not:
					if (!state.stack.empty())
					{
						State popped{ state.stack.back(), state.stack };
						popped.stack.pop_back();
						work.push_back(std::move(popped));
					}
					state.at = statement->end;
					break;
				case Flow::end:
					going = false;
					break;
			}
		}
	}
	return result(false);
}

} // namespace e33::ue::script
