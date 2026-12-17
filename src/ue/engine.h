// Minimal runtime reflection over the retail Half Sword process (UE 5.4.4, build-gated).
// Objects, functions and properties are resolved by name at runtime, so the mod needs no generated SDK
// and tolerates Blueprint layout changes; only core engine layouts are fixed per supported build.
#pragma once
#include "core/owned_outputs.h"
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace hsp::ue {

struct UObject;   // opaque engine types
struct UClass;
struct UFunction;
struct FProperty;
struct FName { int32_t index = 0; int32_t number = 0; };

struct FVector { double x = 0, y = 0, z = 0; };
struct FRotator { double pitch = 0, yaw = 0, roll = 0; };
struct FQuat { double x = 0, y = 0, z = 0, w = 1; };
struct FTransform { FQuat rotation; FVector translation; double pad0 = 0; FVector scale{1, 1, 1}; double pad1 = 0; };
static_assert(sizeof(FTransform) == 0x60, "UE 5.4 FTransform (double, SIMD-aligned)");

// Lifecycle ---------------------------------------------------------------
// Build gate + engine globals; false = unsupported, stay vanilla. An exe outside kBuilds (a game update) is still run when
// it is Unreal 5.4 and its addresses check out or are found again (engine.cpp FindAddresses). force_unknown_build in
// HSPerf.ini tests that path on a known exe: 1 takes it (each known address is checked and kept), 2 keeps none of them
// (every address is searched for, as when a game update moved them all).
bool Init(int forceUnknownBuild = 0);
bool SelfTest();                   // reflection layout checks; call once Kismet classes are loaded
uint64_t BuildKey();               // PE TimeDateStamp << 32 | SizeOfImage
bool KnownExe();                   // the exe is one kBuilds lists, so every address in the source is this exe's
struct TextSection { uint8_t* at = nullptr; uintptr_t rva = 0; size_t size = 0; };
TextSection Text();                // the exe's .text in memory (empty before Init)
void* ProcessEventAddress();
// The function at exe+rva when its bytes start with `prologue` (or, on a known exe, with another mod's hook jump); else nullptr.
void* CheckedFunction(uintptr_t rva, const uint8_t* prologue, size_t prologueSize);
// On an unknown exe whose script VM moved: true until enough script functions are loaded to read it from reflection.
bool ScriptVmPending();
// The one function a native UFunction's exec thunk calls whose bytes start with `prologue`; nullptr for none or several.
void* CalleeOfNative(const UFunction* f, const uint8_t* prologue, size_t prologueSize);

// Names and objects --------------------------------------------------------
std::string NameToString(FName n);
std::string ObjectName(const UObject* o);
std::string FullName(const UObject* o);          // "Class /Outer.Outer.Name"
FName ObjectFName(const UObject* o);
UClass* ClassOf(const UObject* o);
UObject* OuterOf(const UObject* o);
bool IsA(const UObject* o, const UClass* c);
bool IsChildOf(const UClass* c, const UClass* base);   // c == base or derives from it
UClass* SuperOf(const UClass* c);                      // the class it derives from (nullptr at the root)
bool IsDefaultObject(const UObject* o);
bool WasLoaded(const UObject* o);              // loaded from a package (RF_WasLoaded): a placed actor, not a spawned one
bool IsGarbage(const UObject* o);              // destroyed (marked as garbage), not yet freed by garbage collection
int32_t ObjectCount();
int32_t ObjectIndex(const UObject* o);          // GUObjectArray slot (UObjectBase::InternalIndex)
UObject* ObjectAt(int32_t index);
UObject* FindObject(const std::string& name, const char* className = nullptr);   // by object name
std::vector<UObject*> FindInstances(const char* className);                      // non-CDO instances
UObject* DefaultObject(const UClass* c);

// Reflection -----------------------------------------------------------------
UFunction* FindFunction(const UClass* c, const std::string& name);              // walks super classes (cached)
// The same walks, uncached: for a look that must not leave a miss behind for the mod's own lookups (gameplay/game_check.cpp
// looks at classes that may still be loading).
UFunction* FindFunctionNow(const UClass* c, const std::string& name);
FProperty* FindPropertyNow(const void* ustruct, const std::string& name);
std::vector<UFunction*> FunctionsWithPrefix(const UClass* c, const std::string& prefix);
FProperty* FindProperty(const void* ustruct, const std::string& name);         // walks super structs (cached)
// FindFunction and FindProperty remember every (struct, name) answer, a miss included: test 5's hit hook spent 0.146 ms
// per contact walking class chains and making a string of every member name. A struct's answers are dropped when the
// object array no longer holds that struct at its slot under its name, and all of them by FlushReflectionCache (a level
// change: the old level's classes are gone).
void FlushReflectionCache();
struct ReflectionCacheStats { uint64_t hits = 0, misses = 0, dropped = 0; size_t structs = 0; };
ReflectionCacheStats GetReflectionCacheStats();
FProperty* FindPropertyPrefix(const void* ustruct, const std::string& prefix); // user-defined struct members carry _N_GUID suffixes
std::vector<FProperty*> StructProperties(const void* ustruct);                  // the struct's own members (not its supers'), in declaration order
// Native script structs (USTRUCTs such as SlateFontInfo) by name, and their members (super structs' included), so a
// struct's layout is read from the running build rather than hard-coded. HSMMod tools/check_reflection.py checks every
// struct and member name the mod passes to them.
UObject* FindStruct(const std::string& name);                                     // the UScriptStruct, or nullptr
FProperty* StructMember(const UObject* scriptStruct, const std::string& member);  // nullptr when either is missing
int32_t PropertyOffset(const FProperty* p);
// An ArrayProperty's element property (its Inner), or nullptr for any other property or a layout this build does not have.
FProperty* ArrayInner(const FProperty* p);
int32_t PropertySize(const FProperty* p);           // ElementSize
int32_t PropertyArrayDim(const FProperty* p);
uint64_t PropertyFlags(const FProperty* p);         // EPropertyFlags
std::string PropertyName(const FProperty* p);
std::string PropertyType(const FProperty* p);
int32_t ParamsSize(const UFunction* f);
uint32_t FunctionFlags(const UFunction* f);
std::vector<FProperty*> Params(const UFunction* f);
void* FunctionNative(const UFunction* f);           // UFunction::Func: the native thunk, or ProcessInternal for script functions
void SetFunctionNative(UFunction* f, void* native);   // swaps UFunction::Func (the caller keeps the old pointer to chain to)
// A Blueprint function's bytecode as the VM runs it (object and property pointers 8 bytes, FNames 12), and its size.
// nullptr when it has none or the layout check fails (the last byte must be EX_EndOfScript).
uint8_t* ScriptBytes(const UFunction* f, int32_t* size);
// A Blueprint event stub's ubergraph and its entry offset. When set (and the engine's event-graph fast call is compiled
// in), ProcessEvent invokes the ubergraph's Func directly and never this function's Func.
UFunction* EventGraphFunction(const UFunction* f);
int32_t EventGraphCallOffset(const UFunction* f);
// This build's FFrame::Step(FFrame* Stack, UObject* Context, void* Result), which evaluates the next bytecode expression of
// Stack into Result: how a native thunk reads its parameters when a Blueprint calls it. nullptr = prologue not verified.
void* FrameStepAddress();
bool IsScriptFunction(const UFunction* f);          // Func is this build's ProcessInternal (a Blueprint body run by the VM)
// This build's ProcessLocalScriptFunction (UObject*, FFrame&, RESULT_DECL), the one executor every Blueprint function body
// runs through, after checking Func's offset, ProcessInternal's call into it and both prologues. nullptr = not verified.
void* ScriptExecutorAddress();
bool ScriptExecutorForeignHooked();   // the executor starts with another mod's jump (UE4SS's hook); (not used by this mod)

// Calling and field access -----------------------------------------------------
// False (nothing called) when obj is not an object any more: a pointer kept past its object's life.
bool ProcessEvent(UObject* obj, UFunction* fn, void* params);

// Typed member access by reflected property name. Returns nullptr when the property is missing.
void* FieldPtr(UObject* obj, const std::string& property);
template <class T> T* Field(UObject* obj, const std::string& property) { return static_cast<T*>(FieldPtr(obj, property)); }
bool GetBool(UObject* obj, const std::string& property, bool& out);
bool SetBool(UObject* obj, const std::string& property, bool value);   // handles bitfield bools
// A BoolProperty's value at its value address (container + offset), bitfield bools included. False for other types.
bool GetBoolValue(const FProperty* p, const void* value, bool& out);
bool SetBoolValue(const FProperty* p, void* value, bool v);

// Parameter buffer for ProcessEvent, laid out by the function's reflected properties.
class Call {
public:
    Call(UObject* target, UFunction* fn);
    Call(UObject* target, const std::string& functionName);   // resolves on target's class
    bool valid() const { return target_ && fn_; }
    template <class T> Call& set(const std::string& param, const T& v) { if (void* p = slot(param, sizeof(T))) *static_cast<T*>(p) = v; return *this; }
    Call& setName(const std::string& param, FName v) { return set(param, v); }
    // A float or double parameter, whichever the function declares (a native C++ float stays 4 bytes in UE5; the
    // reflection index does not record which).
    Call& setReal(const std::string& param, double v);
    // Deep-copies a reflected value of the parameter's own type (structs with TMap/TArray) from src.
    Call& setFrom(const std::string& param, const void* src);
    void* paramPtr(const std::string& param);        // raw slot (e.g. to read an out struct in place)
    bool invoke();
    template <class T> T get(const std::string& param) { T v{}; if (void* p = slot(param, sizeof(T))) v = *static_cast<T*>(p); return v; }
    UFunction* function() const { return fn_; }
private:
    void* slot(const std::string& param, size_t size);
    UObject* target_ = nullptr;
    UFunction* fn_ = nullptr;
    std::vector<uint8_t> buf_;
};

// A call resolved once for per-frame use: the UFunction and each listed parameter's offset are looked up at
// construction (FindFunction/FindProperty walk names; Call repeats that on every use), so a call is a few stores and one
// ProcessEvent. Parameters are addressed by their index in the constructor's list; put/take require the exact
// reflected size (so a float/double or FVector3f/FVector mix-up reads nothing instead of garbage). The one buffer is
// reused across calls: an out or return value that owns memory (TArray, FString inside a struct) is released by the
// ScopedOutputs guard at the end of its use scope, and before a valid reuse. Prepare against the target's own class
// (overrides resolve there); invoke refuses a target that is not of that class. Re-prepare after a level change.
class PreparedCall {
    struct OutputState {
        std::vector<FProperty*> owning;   // out/return parameters that need a destructor
        std::vector<uint8_t>* buf = nullptr;
        bool ran = false;
        void Release() noexcept;
        void Deactivate() noexcept { buf = nullptr; }
    };
public:
    PreparedCall();
    PreparedCall(const UClass* cls, const std::string& function, std::initializer_list<const char*> params);
    ~PreparedCall();
    // Move-only: a copy would share engine-owned output values. A moved-from call is invalid. A ScopedOutputs guard
    // releases engine-owned values while this call's reflection metadata is valid; the call itself never relies on a
    // global or destructor-time engine callback.
    PreparedCall(const PreparedCall&) = delete;
    PreparedCall& operator=(const PreparedCall&) = delete;
    PreparedCall(PreparedCall&& o) noexcept;
    PreparedCall& operator=(PreparedCall&& o) noexcept;
    [[nodiscard]] core::OwnedOutputs<OutputState> ScopedOutputs();   // scope must cover invoke and take
    bool valid() const { return fn_ != nullptr; }
    template <class T> PreparedCall& put(size_t i, const T& v) { if (void* p = slot(i, sizeof(T))) *static_cast<T*>(p) = v; return *this; }
    template <class T> T take(size_t i) const { T v{}; if (const void* p = slot(i, sizeof(T))) v = *static_cast<const T*>(p); return v; }
    bool invoke(UObject* target);
    UFunction* function() const { return fn_; }
private:
    void* slot(size_t i, size_t size);
    const void* slot(size_t i, size_t size) const;
    const UClass* cls_ = nullptr;
    UFunction* fn_ = nullptr;
    std::vector<int32_t> off_, size_;
    std::vector<uint8_t> buf_;
    std::shared_ptr<OutputState> outputs_;   // allocated only for out/return parameters with destructors
};

FName MakeName(const std::string& s);   // via KismetStringLibrary.Conv_StringToName (game thread only)

// FString/FText as they appear in parameter buffers. FStringArg points at caller-owned storage the engine only reads.
struct FStringArg { const wchar_t* data = nullptr; int32_t num = 0, max = 0; };
struct FStringArgHolder {
    explicit FStringArgHolder(const std::string& s);   // UTF-8 in, UTF-16 for the engine
    std::wstring w; FStringArg arg;
};
// TArray<uint8> header as it appears in parameter buffers. Engine-filled arrays are copied out and left to the engine
// allocator (never freed by the mod); caller-filled arrays point at mod-owned bytes the engine only reads.
struct FByteArray { uint8_t* data = nullptr; int32_t num = 0, max = 0; };
struct FText { uint8_t opaque[0x10] = {}; };          // engine-owned (16 bytes in this build, measured live); pass through only
FText MakeText(const std::string& s);                  // KismetTextLibrary.Conv_StringToText (game thread only)
std::string ReadFString(const void* fstring);          // copy an engine FString into UTF-8

// Engine-side helpers --------------------------------------------------------
uintptr_t ModuleBase();
UClass* FindClass(const std::string& name);            // native or Blueprint class by object name
// The classes of a class object: native, Blueprint, widget and anim Blueprint classes (FindClass looks in each).
inline constexpr const char* kClassKinds[] = {"Class", "BlueprintGeneratedClass", "WidgetBlueprintGeneratedClass", "AnimBlueprintGeneratedClass"};
// Called each time FindClass finds a class by scanning the object array (not from its cache), on the caller's thread,
// with no engine lock held: gameplay/game_check.cpp looks at that class's names then.
using ClassFoundHook = void (*)(const std::string& name, UClass* cls);
void SetClassFoundHook(ClassFoundHook hook);
UObject* SpawnObject(UClass* cls, UObject* outer);     // GameplayStatics.SpawnObject (UObjects incl. UMG widgets)
// Deep copy of one reflected value (structs with TMap/TArray included) via FProperty::CopyValuesInternal.
void CopyPropertyValue(const FProperty* prop, void* dest, const void* src);
// FProperty::ClearValue over all ArrayDim elements: memzero for POD, ClearValueInternal otherwise.
void ClearPropertyValue(const FProperty* prop, void* value);

}  // namespace hsp::ue
