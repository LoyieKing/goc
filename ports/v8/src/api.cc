// What the Go files of this package call. One goroutine at a time is in an
// isolate; the Go side sees to that.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "goc.h"
#include "libplatform/libplatform.h"
#include "v8.h"

namespace {

struct Iso;

// Entries of a list whose head is in the isolate.
template <class T>
struct Linked {
  T *prev, *next;
  void Link(T *head) {
    T *self = static_cast<T *>(this);
    prev = head;
    next = head->next;
    next->prev = prev->next = self;
  }
  void Unlink() {
    prev->next = next;
    next->prev = prev;
  }
};

// A handle that Go holds.
struct Ref : Linked<Ref> {
  v8::Global<v8::Value> value;
};

// Tells Go when a value is garbage: id is not needed any more.
struct Weak : Linked<Weak> {
  Iso *iso;
  v8::Global<v8::Value> value;
  int64_t id;
};

// Lives as long as the JavaScript context, which can be longer than Go's use.
struct Ctx : Linked<Ctx> {
  Iso *iso;
  v8::Global<v8::Context> context;
};

// Memory of ArrayBuffers is outside V8's heap, so its limit has to be here.
// V8 frees on its own threads, too.
class Allocator : public v8::ArrayBuffer::Allocator {
 public:
  explicit Allocator(size_t limit) : limit_(limit) {}
  void *Allocate(size_t n) override { return Take(n) ? Give(std::calloc(n ? n : 1, 1), n) : nullptr; }
  void *AllocateUninitialized(size_t n) override { return Take(n) ? Give(std::malloc(n ? n : 1), n) : nullptr; }
  void Free(void *data, size_t n) override {
    std::free(data);
    used_.fetch_sub(n);
  }
  size_t used() const { return used_.load(); }

 private:
  bool Take(size_t n) {
    size_t used = used_.load();
    do {
      if (limit_ && (n > limit_ || used > limit_ - n)) return false;
    } while (!used_.compare_exchange_weak(used, used + n));
    return true;
  }
  void *Give(void *data, size_t n) {
    if (!data) used_.fetch_sub(n);
    return data;
  }
  const size_t limit_;
  std::atomic<size_t> used_{0};
};

// value.go has the same declarations.
enum Kind : uint32_t { kUndefined, kNull, kBoolean, kNumber, kString, kBigInt, kSymbol, kObject };
enum Flag : uint32_t {
  kFunction = 1, kArray = 2, kPromise = 4, kBytes = 8, kError = 16, kDate = 32, kMap = 64, kSet = 128, kRegExp = 256,
};
struct Val {
  uint32_t kind, flags;
  double number;     // the number, boolean (0 or 1), or sign of a BigInt
  Ref *ref;          // symbols, objects, long strings
  const void *data;  // UTF-8, or the 64-bit words of a BigInt
  int64_t size;
};

enum Status : int32_t { kOk, kThrown, kTerminated, kHeapLimit };

// The outcome of a call; valid until the next.
struct Out {
  Val value;  // the result, or what was thrown
  const void *message;
  int64_t message_size;
  const void *script;
  int64_t script_size;
  const void *stack;
  int64_t stack_size;
  int64_t line, column;
  int64_t cause;  // number of the Go error behind it, or 0
};

struct Iso {
  Iso(void *go, size_t limit) : go(go), allocator(limit) {
    refs.prev = refs.next = &refs;
    weaks.prev = weaks.next = &weaks;
    contexts.prev = contexts.next = &contexts;
  }
  // Go reads these three: isolate.go has the same declarations.
  int64_t dead_count = 0;  // of dead_ids
  int64_t over_limit = 0;  // the heap limit has ended the execution under way
  Out out = {};

  void *const go;  // the *Isolate, which Go keeps alive during calls
  v8::Isolate *isolate = nullptr;
  Allocator allocator;
  v8::Global<v8::Private> cause;
  Ref refs;  // heads of lists
  Weak weaks;
  Ctx contexts;
  std::vector<int64_t> dead_ids;
  size_t heap_limit = 0;
  bool leaving = false;
  std::string text[4];  // what out points to
  std::vector<uint64_t> words;
};

std::unique_ptr<v8::Platform> platform;

// The layout is that of Go's callFrame.
struct CallFrame {
  void *iso;
  int64_t function;
  Ctx *ctx;
  const Val *args;
  int64_t nargs;
  Val receiver;
  Val result;
  int64_t construct;
  int64_t threw;  // result is to be thrown
  int64_t cause;
};

}  // namespace

extern "C" {
__go_extern("github.com/LoyieKing/goc/ports/v8.goCall") void goc_v8_go_call(CallFrame *frame);
}

namespace {

Ref *NewRef(Iso *iso, v8::Local<v8::Value> value) {
  Ref *r = new Ref;
  r->value.Reset(iso->isolate, value);
  r->Link(&iso->refs);
  return r;
}

template <class T>
void Delete(T *x) {
  x->Unlink();
  delete x;
}

void Utf8(v8::Isolate *isolate, v8::Local<v8::String> s, std::string *out) {
  out->resize(s->Utf8LengthV2(isolate));
  s->WriteUtf8V2(isolate, out->data(), out->size(), v8::String::WriteFlags::kReplaceInvalidUtf8);
}

// Strings up to here are copied at once. Only those without a lone surrogate:
// UTF-8 cannot carry it.
constexpr int kShort = 256;

void ToGo(Iso *iso, v8::Local<v8::Value> v, Val *out, std::string *text, std::vector<uint64_t> *words) {
  *out = {};
  if (v.IsEmpty() || v->IsUndefined()) return;
  if (v->IsNumber()) {
    out->kind = kNumber;
    out->number = v.As<v8::Number>()->Value();
  } else if (v->IsString()) {
    out->kind = kString;
    v8::Local<v8::String> s = v.As<v8::String>();
    if (s->Length() <= kShort && s->IsOneByte()) {
      Utf8(iso->isolate, s, text);
      out->data = text->data();
      out->size = text->size();
    } else {
      out->ref = NewRef(iso, v);
    }
  } else if (v->IsBoolean()) {
    out->kind = kBoolean;
    out->number = v->IsTrue();
  } else if (v->IsNull()) {
    out->kind = kNull;
  } else if (v->IsBigInt()) {
    out->kind = kBigInt;
    v8::Local<v8::BigInt> b = v.As<v8::BigInt>();
    int sign, count = b->WordCount();
    words->resize(count);
    b->ToWordsArray(&sign, &count, words->data());
    out->number = sign;
    out->data = words->data();
    out->size = count;
  } else if (v->IsSymbol()) {
    out->kind = kSymbol;
    out->ref = NewRef(iso, v);
  } else {
    out->kind = kObject;
    out->flags = (v->IsFunction() ? kFunction : 0) | (v->IsArray() ? kArray : 0) | (v->IsPromise() ? kPromise : 0) |
                 (v->IsArrayBuffer() || v->IsArrayBufferView() ? kBytes : 0) | (v->IsNativeError() ? kError : 0) |
                 (v->IsDate() ? kDate : 0) | (v->IsMap() ? kMap : 0) | (v->IsSet() ? kSet : 0) |
                 (v->IsRegExp() ? kRegExp : 0);
    out->ref = NewRef(iso, v);
  }
}

// Empty, with an exception, if a string or BigInt is too long.
v8::MaybeLocal<v8::Value> FromGo(Iso *iso, v8::Local<v8::Context> context, const Val &v) {
  v8::Isolate *isolate = iso->isolate;
  if (v.ref) return v.ref->value.Get(isolate);
  switch (v.kind) {
    case kNull:
      return v8::Null(isolate);
    case kBoolean:
      return v8::Boolean::New(isolate, v.number != 0);
    case kNumber:
      return v8::Number::New(isolate, v.number);
    case kString: {
      v8::Local<v8::String> s;
      if (v.size <= v8::String::kMaxLength &&
          v8::String::NewFromUtf8(isolate, static_cast<const char *>(v.data), v8::NewStringType::kNormal,
                                  static_cast<int>(v.size))
              .ToLocal(&s))
        return s;
      isolate->ThrowException(v8::Exception::RangeError(v8::String::NewFromUtf8Literal(isolate, "String too long")));
      return {};
    }
    case kBigInt: {
      v8::Local<v8::BigInt> b;
      if (v8::BigInt::NewFromWords(context, v.number != 0, static_cast<int>(v.size),
                                   static_cast<const uint64_t *>(v.data))
              .ToLocal(&b))
        return b;
      return {};
    }
  }
  return v8::Undefined(isolate);
}

// Everything a call into V8 needs, and what it leaves in iso->out.
class Scope {
 public:
  explicit Scope(Ctx *ctx)
      : iso(ctx->iso), isolate(iso->isolate), isolate_scope_(isolate), handles_(isolate),
        context(ctx->context.Get(isolate)), context_scope_(context), caught_(isolate) {}

  int32_t Return(v8::MaybeLocal<v8::Value> result) {
    v8::Local<v8::Value> v;
    if (!result.ToLocal(&v)) return Failed();
    ToGo(iso, v, &iso->out.value, &iso->text[0], &iso->words);
    return kOk;
  }

  int32_t Failed() {
    Out *out = &iso->out;
    *out = {};
    if (caught_.HasTerminated() || !caught_.HasCaught()) return iso->over_limit ? kHeapLimit : kTerminated;
    v8::Local<v8::Value> thrown = caught_.Exception();
    v8::Local<v8::Message> message = caught_.Message();
    v8::Local<v8::Value> stack, cause, script;
    // This can run JavaScript (Error.prepareStackTrace), which can throw, or
    // come back here and use iso->text: so it goes first.
    v8::TryCatch ignored(isolate);
    if (!caught_.StackTrace(context).ToLocal(&stack)) stack = v8::Undefined(isolate);
    if (ignored.HasTerminated()) return iso->over_limit ? kHeapLimit : kTerminated;
    *out = {};
    if (!message.IsEmpty()) {
      Text(message->Get(), 1, &out->message, &out->message_size);
      script = message->GetScriptOrigin().ResourceName();
      if (!script.IsEmpty() && script->IsString())
        Text(script.As<v8::String>(), 2, &out->script, &out->script_size);
      out->line = message->GetLineNumber(context).FromMaybe(0);
      out->column = message->GetStartColumn(context).FromMaybe(-1) + 1;
    }
    if (stack->IsString())
      Text(stack.As<v8::String>(), 3, &out->stack, &out->stack_size);
    if (thrown->IsObject() &&
        thrown.As<v8::Object>()->GetPrivate(context, iso->cause.Get(isolate)).ToLocal(&cause) && cause->IsNumber())
      out->cause = static_cast<int64_t>(cause.As<v8::Number>()->Value());
    ToGo(iso, thrown, &out->value, &iso->text[0], &iso->words);
    return kThrown;
  }

  Iso *const iso;
  v8::Isolate *const isolate;

 private:
  v8::Isolate::Scope isolate_scope_;
  v8::HandleScope handles_;

 public:
  const v8::Local<v8::Context> context;

 private:
  void Text(v8::Local<v8::String> s, int i, const void **data, int64_t *size) {
    Utf8(isolate, s, &iso->text[i]);
    *data = iso->text[i].data();
    *size = iso->text[i].size();
  }

  v8::Context::Scope context_scope_;
  v8::TryCatch caught_;
};

void Dead(Iso *iso, int64_t id) {
  iso->dead_ids.push_back(id);
  iso->dead_count++;
}

void Watch(Iso *iso, v8::Local<v8::Value> value, int64_t id) {
  Weak *w = new Weak;
  w->iso = iso;
  w->id = id;
  w->value.Reset(iso->isolate, value);
  w->value.SetWeak(
      w,
      [](const v8::WeakCallbackInfo<Weak> &info) {
        Weak *w = info.GetParameter();
        w->value.Reset();
        Dead(w->iso, w->id);
        Delete(w);
      },
      v8::WeakCallbackType::kParameter);
  w->Link(&iso->weaks);
}

// Lets what cannot run JavaScript succeed while the isolate is being
// terminated: the Go function that is asking gets its object, and the
// JavaScript that called it ends all the same.
class Unstopped {
 public:
  explicit Unstopped(v8::Isolate *isolate) : isolate_(isolate), was_(isolate->IsExecutionTerminating()) {
    if (was_) isolate_->CancelTerminateExecution();
  }
  ~Unstopped() {
    if (was_) isolate_->TerminateExecution();
  }

 private:
  v8::Isolate *const isolate_;
  const bool was_;
};

void Called(const v8::FunctionCallbackInfo<v8::Value> &info) {
  v8::Isolate *isolate = info.GetIsolate();
  Iso *iso = static_cast<Iso *>(isolate->GetData(0));
  v8::HandleScope handles(isolate);
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  const int n = info.Length();
  std::vector<Val> args(n);
  std::vector<std::string> text(n);
  std::vector<std::vector<uint64_t>> words(n);
  for (int i = 0; i < n; i++) ToGo(iso, info[i], &args[i], &text[i], &words[i]);
  CallFrame frame = {};
  // A plain call f() has the global object here. Go gets undefined, as a
  // function in strict mode does, which also saves a handle.
  if (info.IsConstructCall() || !info.This()->StrictEquals(context->Global())) {
    std::string none;
    std::vector<uint64_t> no_words;
    ToGo(iso, info.This(), &frame.receiver, &none, &no_words);
  }
  frame.iso = iso->go;
  frame.function = static_cast<int64_t>(info.DataV2().As<v8::Value>().As<v8::Number>()->Value());
  frame.ctx = static_cast<Ctx *>(context->GetAlignedPointerFromEmbedderData(1, v8::kEmbedderDataTypeTagDefault));
  frame.args = args.data();
  frame.nargs = n;
  frame.construct = info.IsConstructCall();
  goc_v8_go_call(&frame);
  if (isolate->IsExecutionTerminating()) {
    if (frame.cause) Dead(iso, frame.cause);
    return;
  }
  v8::Local<v8::Value> result;
  if (!FromGo(iso, context, frame.result).ToLocal(&result)) return;
  if (!frame.threw) {
    info.GetReturnValue().Set(result);
    return;
  }
  if (frame.cause) {
    // A Go error: an Error with its text, which leads back to it.
    result = v8::Exception::Error(result.As<v8::String>());
    result.As<v8::Object>()
        ->SetPrivate(context, iso->cause.Get(isolate), v8::Number::New(isolate, static_cast<double>(frame.cause)))
        .Check();
    Watch(iso, result, frame.cause);
  }
  isolate->ThrowException(result);
}

size_t NearHeapLimit(void *data, size_t current, size_t) {
  Iso *iso = static_cast<Iso *>(data);
  if (!iso->leaving) {
    iso->over_limit = 1;
    iso->isolate->TerminateExecution();
  }
  // Room to get out. V8 ends the process if this is not enough, and only
  // JavaScript can be ended, not a built-in function in the middle of its
  // work: a single one can allocate the largest array there is, 1 GB, and a
  // copy of it. Nothing is reserved.
  return current + (size_t{3} << 30);
}

v8::MaybeLocal<v8::Object> ThisObject(Scope &s, Ref *object) {
  return object->value.Get(s.isolate)->ToObject(s.context);
}

bool Args(Scope &s, const Val *args, int64_t n, std::vector<v8::Local<v8::Value>> *out) {
  out->resize(n);
  for (int64_t i = 0; i < n; i++)
    if (!FromGo(s.iso, s.context, args[i]).ToLocal(&(*out)[i])) return false;
  return true;
}

}  // namespace

extern "C" {

const char *goc_v8_version() { return v8::V8::GetVersion(); }

int32_t goc_v8_init(const char *flags, int32_t single_threaded) {
  v8::V8::SetFlagsFromString(flags);
  platform = single_threaded ? v8::platform::NewSingleThreadedDefaultPlatform() : v8::platform::NewDefaultPlatform();
  v8::V8::InitializePlatform(platform.get());
  return v8::V8::Initialize();
}

Iso *goc_v8_isolate_new(void *go, uint64_t heap_limit, uint64_t buffer_limit) {
  Iso *iso = new Iso(go, buffer_limit);
  v8::Isolate::CreateParams params;
  params.array_buffer_allocator = &iso->allocator;
  if (heap_limit) {
    params.constraints.ConfigureDefaultsFromHeapSize(0, heap_limit);
    iso->heap_limit = params.constraints.max_old_generation_size_in_bytes();
  }
  v8::Isolate *isolate = iso->isolate = v8::Isolate::New(params);
  isolate->SetData(0, iso);
  if (heap_limit) isolate->AddNearHeapLimitCallback(NearHeapLimit, iso);
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handles(isolate);
  iso->cause.Reset(isolate, v8::Private::New(isolate));
  return iso;
}

void goc_v8_isolate_dispose(Iso *iso) {
  {
    v8::Isolate::Scope isolate_scope(iso->isolate);
    while (iso->refs.next != &iso->refs) Delete(iso->refs.next);
    while (iso->weaks.next != &iso->weaks) Delete(iso->weaks.next);
    while (iso->contexts.next != &iso->contexts) Delete(iso->contexts.next);
    iso->cause.Reset();
  }
  v8::platform::NotifyIsolateShutdown(platform.get(), iso->isolate);
  iso->isolate->Dispose();
  delete iso;
}

// From any goroutine.
void goc_v8_terminate(Iso *iso) { iso->isolate->TerminateExecution(); }

void goc_v8_cancel_terminate(Iso *iso) { iso->isolate->CancelTerminateExecution(); }

// After the outermost call that ran JavaScript: tasks V8 has put off, and the
// heap limit back to what it was.
void goc_v8_left(Iso *iso) {
  v8::Isolate::Scope isolate_scope(iso->isolate);
  while (v8::platform::PumpMessageLoop(platform.get(), iso->isolate)) {
  }
  if (!iso->over_limit) return;
  iso->isolate->CancelTerminateExecution();
  // V8 does not go below what is in use, so first find out what is.
  iso->leaving = true;
  iso->isolate->LowMemoryNotification();
  iso->leaving = false;
  iso->isolate->RemoveNearHeapLimitCallback(NearHeapLimit, iso->heap_limit);
  iso->isolate->AddNearHeapLimitCallback(NearHeapLimit, iso);
  iso->over_limit = 0;
}

// Takes one of dead_ids, of which there are dead_count.
int64_t goc_v8_dead(Iso *iso) {
  int64_t id = iso->dead_ids.back();
  iso->dead_ids.pop_back();
  iso->dead_count--;
  return id;
}

void goc_v8_release(Iso *iso, Ref *const *refs, int64_t n) {
  v8::Isolate::Scope isolate_scope(iso->isolate);
  for (int64_t i = 0; i < n; i++) Delete(refs[i]);
}

void goc_v8_low_memory(Iso *iso) {
  v8::Isolate::Scope isolate_scope(iso->isolate);
  iso->isolate->LowMemoryNotification();
}

void goc_v8_heap(Iso *iso, uint64_t *out) {
  v8::HeapStatistics h;
  iso->isolate->GetHeapStatistics(&h);
  out[0] = h.used_heap_size();
  out[1] = h.total_heap_size();
  out[2] = h.heap_size_limit();
  out[3] = iso->allocator.used();
}

Ctx *goc_v8_context_new(Iso *iso) {
  v8::Isolate::Scope isolate_scope(iso->isolate);
  v8::HandleScope handles(iso->isolate);
  Unstopped unstopped(iso->isolate);
  v8::Local<v8::Context> context = v8::Context::New(iso->isolate);
  if (context.IsEmpty()) return nullptr;
  Ctx *ctx = new Ctx;
  ctx->iso = iso;
  ctx->Link(&iso->contexts);
  ctx->context.Reset(iso->isolate, context);
  context->SetAlignedPointerInEmbedderData(1, ctx, v8::kEmbedderDataTypeTagDefault);
  return ctx;
}

// Go does not use ctx any more, but a function of the context can still be
// called from another one.
void goc_v8_context_close(Ctx *ctx) {
  // The notification drops the queued TurboFan jobs, which needs the isolate.
  v8::Isolate::Scope isolate_scope(ctx->iso->isolate);
  v8::HandleScope handles(ctx->iso->isolate);
  ctx->context.SetWeak(
      ctx,
      [](const v8::WeakCallbackInfo<Ctx> &info) {
        info.GetParameter()->context.Reset();
        Delete(info.GetParameter());
      },
      v8::WeakCallbackType::kParameter);
  ctx->iso->isolate->ContextDisposedNotification(v8::ContextDependants::kSomeDependants);
}

int32_t goc_v8_eval(Ctx *ctx, const Val *source, const Val *name) {
  Scope s(ctx);
  v8::Local<v8::Value> text, file;
  v8::Local<v8::Script> script;
  if (!FromGo(s.iso, s.context, *source).ToLocal(&text) || !FromGo(s.iso, s.context, *name).ToLocal(&file))
    return s.Failed();
  v8::ScriptOrigin origin(file);
  if (!v8::Script::Compile(s.context, text.As<v8::String>(), &origin).ToLocal(&script)) return s.Failed();
  return s.Return(script->Run(s.context));
}

int32_t goc_v8_global(Ctx *ctx) {
  Scope s(ctx);
  return s.Return(s.context->Global().As<v8::Value>());
}

int32_t goc_v8_object(Ctx *ctx) {
  Scope s(ctx);
  return s.Return(v8::Object::New(s.isolate).As<v8::Value>());
}

int32_t goc_v8_array(Ctx *ctx, const Val *elements, int64_t n) {
  Scope s(ctx);
  std::vector<v8::Local<v8::Value>> values;
  if (!Args(s, elements, n, &values)) return s.Failed();
  return s.Return(v8::Array::New(s.isolate, values.data(), values.size()).As<v8::Value>());
}

int32_t goc_v8_function(Ctx *ctx, const Val *name, int64_t id) {
  Scope s(ctx);
  Unstopped unstopped(s.isolate);
  v8::Local<v8::Value> text;
  v8::Local<v8::Function> f;
  if (!FromGo(s.iso, s.context, *name).ToLocal(&text) ||
      !v8::Function::New(s.context, Called, v8::Number::New(s.isolate, static_cast<double>(id))).ToLocal(&f))
    return s.Failed();
  f->SetName(text.As<v8::String>());
  Watch(s.iso, f, id);
  return s.Return(f.As<v8::Value>());
}

// What a Go function throws if it wants an error of a certain class.
int32_t goc_v8_error(Ctx *ctx, int32_t type, const Val *message) {
  Scope s(ctx);
  Unstopped unstopped(s.isolate);
  v8::Local<v8::Value> text;
  if (!FromGo(s.iso, s.context, *message).ToLocal(&text)) return s.Failed();
  v8::Local<v8::String> t = text.As<v8::String>();
  switch (type) {
    case 1:
      return s.Return(v8::Exception::TypeError(t));
    case 2:
      return s.Return(v8::Exception::RangeError(t));
    case 3:
      return s.Return(v8::Exception::SyntaxError(t));
    case 4:
      return s.Return(v8::Exception::ReferenceError(t));
  }
  return s.Return(v8::Exception::Error(t));
}

int32_t goc_v8_buffer(Ctx *ctx, const void *data, int64_t size) {
  Scope s(ctx);
  v8::Local<v8::ArrayBuffer> buffer;
  if (!v8::ArrayBuffer::MaybeNew(s.isolate, size, v8::BackingStoreInitializationMode::kUninitialized).ToLocal(&buffer)) {
    s.isolate->ThrowException(
        v8::Exception::RangeError(v8::String::NewFromUtf8Literal(s.isolate, "Array buffer allocation failed")));
    return s.Failed();
  }
  if (size) std::memcpy(buffer->Data(), data, size);
  return s.Return(buffer.As<v8::Value>());
}

// The bytes of an ArrayBuffer or a view: their number, and at most size of them
// copied to data.
int64_t goc_v8_bytes(Ctx *ctx, Ref *ref, void *data, int64_t size) {
  Scope s(ctx);
  v8::Local<v8::Value> v = ref->value.Get(s.isolate);
  size_t n, length;
  if (v->IsArrayBuffer()) {
    v8::Local<v8::ArrayBuffer> b = v.As<v8::ArrayBuffer>();
    length = b->ByteLength();
    n = std::min<size_t>(length, size);
    if (n) std::memcpy(data, b->Data(), n);
  } else {
    v8::Local<v8::ArrayBufferView> view = v.As<v8::ArrayBufferView>();
    length = view->ByteLength();
    n = std::min<size_t>(length, size);
    if (n) view->CopyContents(data, n);
  }
  return length;
}

int32_t goc_v8_get(Ctx *ctx, Ref *object, const Val *key) {
  Scope s(ctx);
  v8::Local<v8::Object> o;
  v8::Local<v8::Value> k;
  if (!ThisObject(s, object).ToLocal(&o) || !FromGo(s.iso, s.context, *key).ToLocal(&k)) return s.Failed();
  return s.Return(o->Get(s.context, k));
}

int32_t goc_v8_set(Ctx *ctx, Ref *object, const Val *key, const Val *value) {
  Scope s(ctx);
  v8::Local<v8::Object> o;
  v8::Local<v8::Value> k, v;
  if (!ThisObject(s, object).ToLocal(&o) || !FromGo(s.iso, s.context, *key).ToLocal(&k) ||
      !FromGo(s.iso, s.context, *value).ToLocal(&v) || o->Set(s.context, k, v).IsNothing())
    return s.Failed();
  return kOk;
}

// The value is a boolean: whether the property is there, or was deleted.
int32_t goc_v8_has(Ctx *ctx, Ref *object, const Val *key, int32_t remove) {
  Scope s(ctx);
  v8::Local<v8::Object> o;
  v8::Local<v8::Value> k;
  bool yes;
  if (!ThisObject(s, object).ToLocal(&o) || !FromGo(s.iso, s.context, *key).ToLocal(&k) ||
      !(remove ? o->Delete(s.context, k) : o->Has(s.context, k)).To(&yes))
    return s.Failed();
  return s.Return(v8::Boolean::New(s.isolate, yes).As<v8::Value>());
}

int32_t goc_v8_keys(Ctx *ctx, Ref *object) {
  Scope s(ctx);
  v8::Local<v8::Object> o;
  v8::Local<v8::Array> keys;
  if (!ThisObject(s, object).ToLocal(&o) ||
      !o->GetOwnPropertyNames(s.context,
                              static_cast<v8::PropertyFilter>(v8::ONLY_ENUMERABLE | v8::SKIP_SYMBOLS),
                              v8::KeyConversionMode::kConvertToString)
           .ToLocal(&keys))
    return s.Failed();
  return s.Return(keys.As<v8::Value>());
}

int32_t goc_v8_call(Ctx *ctx, Ref *function, const Val *receiver, const Val *args, int64_t n, int32_t construct) {
  Scope s(ctx);
  v8::Local<v8::Function> f = function->value.Get(s.isolate).As<v8::Function>();
  v8::Local<v8::Value> self;
  std::vector<v8::Local<v8::Value>> values;
  if (!Args(s, args, n, &values) || !FromGo(s.iso, s.context, *receiver).ToLocal(&self)) return s.Failed();
  if (construct) {
    v8::Local<v8::Object> made;
    if (!f->NewInstance(s.context, static_cast<int>(n), values.data()).ToLocal(&made)) return s.Failed();
    return s.Return(made.As<v8::Value>());
  }
  return s.Return(f->Call(s.context, self, static_cast<int>(n), values.data()));
}

// JavaScript's String(value), in out.message whatever its length.
int32_t goc_v8_string(Ctx *ctx, Ref *ref) {
  Scope s(ctx);
  v8::Local<v8::Value> v = ref->value.Get(s.isolate);
  v8::Local<v8::String> text;
  if (!(v->IsSymbol() ? v->ToDetailString(s.context) : v->ToString(s.context)).ToLocal(&text)) return s.Failed();
  Utf8(s.isolate, text, &s.iso->text[1]);
  s.iso->out = {};
  s.iso->out.message = s.iso->text[1].data();
  s.iso->out.message_size = s.iso->text[1].size();
  return kOk;
}

int32_t goc_v8_same(Ctx *ctx, Ref *a, Ref *b) {
  Scope s(ctx);
  return a->value.Get(s.isolate)->StrictEquals(b->value.Get(s.isolate));
}

// The state; the result, if there is one, is the value.
int32_t goc_v8_promise(Ctx *ctx, Ref *ref) {
  Scope s(ctx);
  v8::Local<v8::Promise> p = ref->value.Get(s.isolate).As<v8::Promise>();
  s.iso->out = {};
  if (p->State() == v8::Promise::kPending) return 0;
  s.Return(p->Result());
  return p->State() == v8::Promise::kFulfilled ? 1 : 2;
}

// The value is the resolver, an object; its promise is goc_v8_resolver_promise.
int32_t goc_v8_resolver(Ctx *ctx) {
  Scope s(ctx);
  v8::Local<v8::Promise::Resolver> r;
  if (!v8::Promise::Resolver::New(s.context).ToLocal(&r)) return s.Failed();
  return s.Return(r.As<v8::Value>());
}

int32_t goc_v8_resolver_promise(Ctx *ctx, Ref *resolver) {
  Scope s(ctx);
  return s.Return(resolver->value.Get(s.isolate).As<v8::Promise::Resolver>()->GetPromise().As<v8::Value>());
}

int32_t goc_v8_settle(Ctx *ctx, Ref *resolver, const Val *value, int32_t reject) {
  Scope s(ctx);
  v8::Local<v8::Promise::Resolver> r = resolver->value.Get(s.isolate).As<v8::Promise::Resolver>();
  v8::Local<v8::Value> v;
  if (!FromGo(s.iso, s.context, *value).ToLocal(&v) ||
      (reject ? r->Reject(s.context, v) : r->Resolve(s.context, v)).IsNothing())
    return s.Failed();
  return kOk;
}

int32_t goc_v8_json(Ctx *ctx, const Val *value, int32_t parse) {
  Scope s(ctx);
  v8::Local<v8::Value> v;
  if (!FromGo(s.iso, s.context, *value).ToLocal(&v)) return s.Failed();
  if (parse) return s.Return(v8::JSON::Parse(s.context, v.As<v8::String>()));
  v8::Local<v8::String> text;
  if (!v8::JSON::Stringify(s.context, v).ToLocal(&text)) return s.Failed();
  return s.Return(text.As<v8::Value>());
}

}  // extern "C"
