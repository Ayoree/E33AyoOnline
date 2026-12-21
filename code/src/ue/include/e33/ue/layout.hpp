#pragma once

#include <cstdint>

// Reflection needs these UE 5.4.4 offsets to read its own metadata.
// Startup checks them against live objects before use.
namespace e33::ue::layout
{

// FUObjectArray (the global the ue.object_array signature resolves to) and its chunked storage
namespace object_array
{
inline constexpr std::uint32_t chunks = 0x10; // FUObjectItem** (table of chunks)
inline constexpr std::uint32_t num_elements = 0x24; // int32
inline constexpr std::uint32_t num_chunks = 0x2C; // int32
inline constexpr std::uint32_t master_serial = 0xB0; // int32, atomically incremented
inline constexpr std::int32_t elements_per_chunk = 0x10000;
} // namespace object_array

// FUObjectItem, one entry of a chunk
namespace object_item
{
inline constexpr std::uint32_t size = 0x18;
inline constexpr std::uint32_t object = 0x0; // UObject*
inline constexpr std::uint32_t flags = 0x8; // int32, EInternalObjectFlags
inline constexpr std::uint32_t serial_number = 0x10; // int32
} // namespace object_item

// EInternalObjectFlags on object_item::flags
inline constexpr std::int32_t internal_flag_garbage = 1 << 21;
inline constexpr std::int32_t internal_flag_root_set = 1 << 30;

// FNamePool (the global the ue.name_pool signature resolves to)
namespace name_pool
{
inline constexpr std::uint32_t blocks = 0x10; // array of block pointers, one 8-byte pointer each
inline constexpr std::uint32_t max_blocks = 1u << 13; // the array's length (FNameMaxBlockBits 13)
} // namespace name_pool

// An FName value: two int32 side by side
namespace fname
{
inline constexpr std::uint32_t comparison_index = 0x0;
inline constexpr std::uint32_t number = 0x4;
} // namespace fname

namespace uobject
{
inline constexpr std::uint32_t object_flags = 0x8; // uint32, EObjectFlags
inline constexpr std::uint32_t internal_index = 0xC; // int32
inline constexpr std::uint32_t class_private = 0x10; // UClass*
inline constexpr std::uint32_t name_private = 0x18; // FName
inline constexpr std::uint32_t outer_private = 0x20; // UObject*
} // namespace uobject

// EObjectFlags on uobject::object_flags
inline constexpr std::uint32_t object_flag_class_default = 0x10;
inline constexpr std::uint32_t object_flag_archetype = 0x20;
inline constexpr std::uint32_t object_flag_was_loaded = 0x80000;
inline constexpr std::uint32_t object_flag_garbage = 1u << 30;

namespace ufield
{
inline constexpr std::uint32_t next = 0x28; // UField*
} // namespace ufield

namespace ustruct
{
inline constexpr std::uint32_t super_struct = 0x40; // UStruct*
inline constexpr std::uint32_t children = 0x48; // UField* (functions and nested types)
inline constexpr std::uint32_t child_properties = 0x50; // FField*
inline constexpr std::uint32_t properties_size = 0x58; // int32
inline constexpr std::uint32_t script = 0x60; // TArray<uint8>: the bytecode, its Num at 0x68
} // namespace ustruct

namespace uclass
{
inline constexpr std::uint32_t class_default_object = 0x110; // UObject*
} // namespace uclass

namespace ufunction
{
inline constexpr std::uint32_t function_flags = 0xB0; // uint32
inline constexpr std::uint32_t num_parms = 0xB4; // uint8
inline constexpr std::uint32_t parms_size = 0xB6; // uint16
inline constexpr std::uint32_t return_value_offset = 0xB8; // uint16, 0xFFFF when there is no return value
inline constexpr std::uint32_t func = 0xD8; // native entry (FNativeFuncPtr)
} // namespace ufunction

// EFunctionFlags on ufunction::function_flags
inline constexpr std::uint32_t func_native = 0x400;
inline constexpr std::uint32_t func_static = 0x2000;
inline constexpr std::uint32_t func_ubergraph = 0x8000;

namespace ffield
{
inline constexpr std::uint32_t class_private = 0x8; // FFieldClass*
inline constexpr std::uint32_t owner = 0x10; // FFieldVariant (an FField* or a UObject*)
inline constexpr std::uint32_t next = 0x18; // FField*
inline constexpr std::uint32_t name_private = 0x20; // FName
} // namespace ffield

namespace ffield_class
{
inline constexpr std::uint32_t name = 0x0; // FName of the property class ("IntProperty", ...)
} // namespace ffield_class

namespace fproperty
{
inline constexpr std::uint32_t array_dim = 0x30; // int32
inline constexpr std::uint32_t element_size = 0x34; // int32
inline constexpr std::uint32_t property_flags = 0x38; // uint64
inline constexpr std::uint32_t offset_internal = 0x44; // int32
} // namespace fproperty

// EPropertyFlags on fproperty::property_flags
inline constexpr std::uint64_t cpf_const_parm = 0x2;
inline constexpr std::uint64_t cpf_parm = 0x80;
inline constexpr std::uint64_t cpf_out_parm = 0x100;
inline constexpr std::uint64_t cpf_return_parm = 0x400;

namespace fbool_property
{
inline constexpr std::uint32_t byte_mask = 0x72; // uint8, what true sets: 1 for a native bool, else the bit
inline constexpr std::uint32_t field_mask = 0x73; // uint8, the bit this bool occupies in its byte
} // namespace fbool_property

namespace fstruct_property
{
inline constexpr std::uint32_t inner_struct = 0x70; // UScriptStruct*
} // namespace fstruct_property

namespace farray_property
{
inline constexpr std::uint32_t inner = 0x78; // FProperty*, the element; ArrayFlags come first
} // namespace farray_property

namespace fobject_property
{
inline constexpr std::uint32_t property_class = 0x70; // UClass*
} // namespace fobject_property

// TSoftObjectPtr: an FWeakObjectPtr, then FSoftObjectPath {FTopLevelAssetPath {FName package; FName asset}; FString
// sub path}
namespace soft_object_ptr
{
inline constexpr std::uint32_t weak = 0x00; // FWeakObjectPtr, zero until the engine resolves the path
inline constexpr std::uint32_t package = 0x08; // FName
inline constexpr std::uint32_t asset = 0x10; // FName
inline constexpr std::uint32_t sub_path = 0x18; // FString
inline constexpr std::uint32_t size = 0x28;
} // namespace soft_object_ptr

namespace fenum_property
{
inline constexpr std::uint32_t enum_object = 0x78; // UEnum*
} // namespace fenum_property

namespace fmap_property
{
inline constexpr std::uint32_t key = 0x70; // FProperty*
inline constexpr std::uint32_t value = 0x78; // FProperty*
// FScriptMapLayout: ValueOffset, then FScriptSetLayout {HashNextIdOffset, HashIndexOffset, Size,
// FScriptSparseArrayLayout {Alignment, Size}}, int32 each
inline constexpr std::uint32_t value_offset = 0x80; // int32, the value in a pair; the key is at 0
inline constexpr std::uint32_t element_size = 0x94; // int32, the sparse array's stride
inline constexpr std::uint32_t map_flags = 0x98; // uint8, EMapPropertyFlags
} // namespace fmap_property

// EMapPropertyFlags on fmap_property::map_flags: a map frozen in a memory image, laid out otherwise
inline constexpr std::uint8_t map_uses_memory_image = 0x1;

// FScriptMap with the default allocators: a sparse array of pairs (its data, its allocation bits, its free list),
// then the hash
namespace script_map
{
inline constexpr std::uint32_t data = 0x00; // the elements
inline constexpr std::uint32_t data_num = 0x08; // int32, allocated and free slots
inline constexpr std::uint32_t bits_inline = 0x10; // uint32[4], the allocation bits while they fit
inline constexpr std::uint32_t bits_secondary = 0x20; // uint32*, the allocation bits once they do not
inline constexpr std::uint32_t num_bits = 0x28; // int32
inline constexpr std::uint32_t num_free = 0x34; // int32
inline constexpr std::uint32_t hash_secondary = 0x40; // int32*, the hash once it has more than one bucket
inline constexpr std::uint32_t size = 0x50;
} // namespace script_map

// FScriptDelegate, an element of a MulticastInlineDelegateProperty's FMulticastScriptDelegate (a TArray of them)
namespace fscript_delegate
{
inline constexpr std::uint32_t object = 0x00; // FWeakObjectPtr {ObjectIndex; ObjectSerialNumber}
inline constexpr std::uint32_t function_name = 0x08; // FName
inline constexpr std::uint32_t size = 0x10;
} // namespace fscript_delegate

// FText: its text data (an ITextData*, null only after a move), then its flags
namespace ftext
{
inline constexpr std::uint32_t data = 0x0; // ITextData*
inline constexpr std::uint32_t flags = 0x8; // uint32
inline constexpr std::uint32_t size = 0x10;
} // namespace ftext

// ITextData's virtual functions, by their byte offset in its vtable: it counts its own references and frees itself at
// the last release
namespace text_data
{
inline constexpr std::uint32_t add_ref = 0x8;
inline constexpr std::uint32_t release = 0x10;
} // namespace text_data

// FFrame: the Blueprint VM stack frame
namespace fframe
{
inline constexpr std::uint32_t node = 0x10; // UFunction*
inline constexpr std::uint32_t object = 0x18; // UObject*
inline constexpr std::uint32_t code = 0x20; // uint8* bytecode cursor, null for a ProcessEvent frame
inline constexpr std::uint32_t locals = 0x28; // uint8*
inline constexpr std::uint32_t most_recent_property = 0x30; // FProperty*
inline constexpr std::uint32_t most_recent_address = 0x38; // uint8*
inline constexpr std::uint32_t out_parms = 0x80; // FOutParmRec*
inline constexpr std::uint32_t current_native_function = 0x90; // UFunction*
} // namespace fframe

// FOutParmRec
namespace out_parm
{
inline constexpr std::uint32_t property = 0x0; // FProperty*
inline constexpr std::uint32_t prop_addr = 0x8; // uint8*
inline constexpr std::uint32_t next_out_parm = 0x10; // FOutParmRec*
} // namespace out_parm

// ULevel: its actor list is not a reflected property
namespace ulevel
{
inline constexpr std::uint32_t actors = 0xA0; // TArray<AActor*>
} // namespace ulevel

// VM opcodes used to walk a parameter list (EExprToken)
inline constexpr std::uint8_t ex_return = 0x04;
inline constexpr std::uint8_t ex_nothing = 0x0B;
inline constexpr std::uint8_t ex_end_function_parms = 0x16;

} // namespace e33::ue::layout
