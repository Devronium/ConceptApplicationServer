# conceptc: a Concept to C compiler

`conceptc` translates a subset of the Concept language into one self-contained C file and calls a C compiler to build
a native program. It is written in C, runs on Windows and Linux, and can build programs for amd64, i386, arm and arm64.
The generated program does not need the Concept interpreter.

## Build the compiler

    make                      # Linux / macOS: needs only a C99 compiler
    build.bat                 # Windows with MinGW-w64 (set CC=clang or "zig cc" to use another compiler)

`bin/conceptc-linux-amd64` is a ready-made static build for Linux amd64.

## Use

    conceptc tests/test_tree.con                 # builds ./test_tree for this machine
    conceptc -S -o out.c prog.con                # only write the C file
    conceptc --os windows --target i386 prog.con -o prog.exe
    conceptc --os linux   --target arm  prog.con -o prog

| `--os` | `--target` | default C compiler command |
|---|---|---|
| linux | amd64 / i386 | `gcc -m64` / `gcc -m32` (needs 32-bit libc for i386) |
| linux | arm / arm64 | `arm-linux-gnueabihf-gcc` / `aarch64-linux-gnu-gcc` |
| windows | amd64 / i386 | `x86_64-w64-mingw32-gcc` / `i686-w64-mingw32-gcc` (linked with `-static`) |
| windows | arm / arm64 | `armv7-w64-mingw32-gcc` / `aarch64-w64-mingw32-gcc` (llvm-mingw) |

Any other compiler can be given with `--cc`, for example with Zig (one binary that cross compiles everything):

    conceptc --cc "zig cc -target x86-linux-gnu"        prog.con -o prog32
    conceptc --cc "zig cc -target arm-linux-gnueabihf"  prog.con -o prog_arm
    conceptc --cc "zig cc -target x86_64-windows-gnu"   prog.con -o prog.exe

Other options: `--icon FILE` and `--no-icon` (Windows icon, below), `--keep-c` (keep the generated C file), `--cflags "FLAGS"`, `-O0`..`-O3` (default `-O3`) and
`--module-path DIRS` (see the binary modules below).

The generated C needs only the C library, no `-lm`. A program that imports binary modules also needs `-ldl` on Linux
(added automatically). `CLArg()` returns the command line arguments of the compiled program (without the program name).
When the output is a terminal, every `echo` is flushed at once.

## Supported subset

* classes with `var` members (initializers allowed), constructors, methods, default parameter values, `this`, `new`;
  the program starts at the constructor of class `Main`
* numbers, strings (escapes, `$name` and `${expr}` interpolation), arrays (`[a, b, "k" => v]`, indexing, `+`, `length`,
  `delete a[i]`)
* all Concept operators from `+ - * / %` to `?? && || << >> & ^ | ~ !`, `c ? a : b` (only the chosen side is evaluated), the compound assignments, `++ --`, `value`, `typeof`,
  `classof`, with the operand rules of the interpreter (`1 + "2"` is 3, `"1" + 2` is "12")
* delegates: `var a = obj.method;` (also `this.method`) binds a method to an object and `a(...)` calls it. Delegates can be
  stored in variables, members and arrays, compared with `==`, and called as `obj.member(...)` or `array[i](...)`.
  `function(params) { ... }` is an anonymous function: like in the interpreter it is a hidden method of the class, so it
  sees `this` but **not** the local variables of the function that created it. `typeof` gives `"delegate"`
* properties: `property name { get member_or_method, set method }` (either part may be left out; the getter may be a plain
  member). Reading calls the getter, writing calls the setter with the value, and `+=`, `++` and so on work through both.
  Assigning a property that has no setter is a runtime error
* by-reference parameters: `f(var x)`. The argument can be a variable, a member (`this.n`, `o.n`) or an array element
  (`a[i]`); the new value is stored back when the method returns (copy-in/copy-out, so the callee does not see changes
  made through another alias while it runs). Works for methods, static methods, `Parent::m()`, constructors and `super()`.
  Not for delegate calls (the value is not stored back there), and the caller finds out which parameters are by reference
  from the method name, so any method of that name counts. A non-variable argument is accepted and simply discarded
* `echo` of arrays, objects and delegates, as in the interpreter: an array prints as `Array {`, one line per element
  `  [index,"key"] => value` (nested arrays indented two spaces deeper) and `}`; an array that contains itself prints
  `This array`, one that contains its parent `Parent array`, and nesting deeper than level 10 prints `Array`; an object prints
  its class name and a delegate `Class::method`
* a line that starts with `#` (after optional spaces) is a comment, so a script can begin with `#!/usr/local/bin/...`
* runtime errors print the call stack: `Class.method (file:line)`, innermost call first, with the line that was running in
  each method (the line of the statement, or of the loop condition). `--no-trace` leaves the stack and the line tracking out
  of the generated program
* `if/else`, `while`, `do/while`, `for`, `break`, `continue`, `return`, `echo`
* `switch (x) { case 1: ... case "a": case "b": ... default: ... }`: cases are compared with `==`, they fall through until a
  `break`, `continue` inside a switch applies to the loop around it
* `try { ... } catch (var e) { ... }` and `throw value;` (a string, a number or an object, e.g. `throw new Error(...)`).
  `try` does not catch runtime errors (division by 0, undefined member...): as in the interpreter they are printed and the
  program goes on (see "Runtime errors" below). An exception that nobody catches ends the program with
  `Runtime error: Uncaught exception ...` and the call stack. Exceptions use `setjmp/longjmp`: objects that were only
  referenced by the variables of the functions that the exception skips are not freed (a leak, not a crash). There is no
  `finally` (the interpreter has none). An exception thrown inside a callback that a module calls is not supported
* the interpreter's compile-time constants `@line`, `@filename`, `@path`, `@class`, `@member`, `@time`
* string escapes `\xH`/`\xHH`, octal `\ooo` (`\0`, `\033`) and `\n \r \t \b \a \f \v` as in the interpreter
* `s++` on a string removes its first character; `new []` is an empty array; `var[] name;` also works for members;
  `override Name;` (a bare declaration) is accepted; a method name used as a value (`loop.onRead(handler)`) is a delegate
  to that method; `=&` is `=` that ignores `operator=` (`a =& 5;`); `= &x` is a syntax error as in Concept; `f(var buf = "")` passes the variable `buf`
* `var` declares a variable for the whole function, also inside an expression: `while ((var dp = readdir(d)) != 0) { ... }`
* `define NAME expr` constants, `var[] name;` array locals
* `static` methods, called as `Class.method(...)` or `Class::method(...)` (static variables are not supported)
* the interpreter's built-ins (compiled in, see "Built-ins" below); every other function comes from an imported binary
  module (see below)

Not supported (reported as a compile error with the line number): `static var`,
`foreach`, `async/await`, the bare `{ ... }` form of an anonymous function, delegates to static methods, `RegExp` and `Loop`
(the built-in classes), `var[]` array parameters and `operator` overloading members (ignored with a warning). Many classes
of the CAS Include framework still do not compile, because they use `throw` and similar. Binary modules are supported through `import`.

## Inheritance (`extends`)

`class C extends A extends B { ... }` takes the members of the listed classes, in that order, then adds its own. The parents must be
defined before the class (or earlier in an included file).

* members: the variables of all parents (with their initial values) and their methods and properties. A member of the
  class itself replaces an inherited one (`override` is accepted but not required). When two parents define the same
  method, the class has to define it too (otherwise a compile error), unless both inherited the same one from a common
  ancestor
* initial values of all variables are set when the object is created, before any constructor runs. Constructors are not
  called automatically: `super(args)` calls the constructor of the first parent, and `B(args)` calls the one of another parent
* methods called by name are virtual: a method of a parent that calls `speak()` runs the `speak()` of the real class of
  the object. `Parent::method(args)` calls the version of that class on the current object (the overridden one)
* `classof` gives the class that was created. A subclass can use all the parents' private members (access modifiers are not
  checked)

## `include`

`include File.con`, `include "File.con"` and `include dir/File.con` (a `;` at the end is accepted) parse the file as part of
the program. The file is searched in the directory of the including file, then in `--include-path DIRS` (`:` separated,
`;` on Windows), then in `CONCEPT_INCLUDE_PATH`, then in the current directory; `.con` is added when the name has no
extension. Every file is included once (cycles are fine), and nesting works relative to each file. Compile errors are
reported with the name of the included file.

## Binary Concept modules (`import`)

`import standard.coding.base64` (or any other module name) loads the module `standard.coding.base64.so` (`.dll` on Windows)
**when the program starts**, and every function that is not defined in the program is looked up in the loaded modules
**at run time**, the same way the interpreter does it (`CONCEPT_name`, then `CONCEPT__name`). Constants defined by the
modules (`M_PI`, ...) work too.

    import standard.coding.base64
    import standard.C.math

    class Main {
        Main() {
            var e = mime_encode("Hello");
            echo mime_decode(e) + " " + sin(M_PI / 2) + "\n";
        }
    }

    conceptc prog.con -o prog
    CONCEPT_MODULE_PATH=/path/to/modules ./prog

Modules are searched in this order: `CONCEPT_MODULE_PATH` (environment, `:` separated, `;` on Windows), the directories
given with `--module-path` when the program was compiled (a default baked into the executable, not needed to run the
compiler), the directory of the executable, `.`, `./lib`, then the system search path (`LD_LIBRARY_PATH` / `PATH`).
A module that cannot be loaded stops the program at start with `Runtime error: cannot load module '...'` (with the loader's
reason when the file exists but is not valid, for example a module built for another processor). The module must be built
for the **same processor and system as the compiled program** (an amd64 program needs amd64 modules, and so on).

Nothing from the modules is built into the compiler: `clock()` needs `standard.C.time`, and a missing module file is an
error at program start. Only what the interpreter itself has built in (next section) is compiled in.

## Built-ins

These exist in the interpreter core (`BuiltIns.cpp`) and need no `import`:

* functions: `CLArg()`; math `abs acos acosh asin asinh atan atanh atan2 cbrt ceil cos cosh exp expm1 floor hypot log log1p
  log10 log2 pow round sin sinh sqrt tan tanh trunc rand srand`; time `milliseconds time timezone localtime gmtime
  formatdate __epoch`; `callstack` (always an empty array here); logging `log_log log_level log_quiet log_colors log_file`
* constants: `M_PI M_E M_LOG2E ... M_SQRT1_2`, `DBL_*`, `LOG_TRACE LOG_DEBUG LOG_INFO LOG_WARN LOG_ERROR LOG_FATAL` and
  `LOG_THIS`, which stands for two arguments: the source file name and the line (`console.log(LOG_THIS, "text")`)
  The interpreter's compile-time constants `@line`, `@filename`, `@path`, `@class`, `@member` and `@time` are supported (`@class` is the class that defines the method, `@member` the method name).
* classes: `Math` (`Math.floor(x)` / `Math::floor(x)` ...), `console` (`trace info log debug warn error critical colors
  level use_file quiet`; messages go to stderr in the interpreter's format, `HH:MM:SS.mmm LEVEL file:line: text`),
  `Date` (without the `-` operator) and `Error`. `console`, `Date` and `Error` are the interpreter's own Concept source
  (`conceptc_builtin.con`, embedded in the compiler) compiled together with the program, only when the program mentions
  them; a class of the same name defined by the program takes precedence.
* not available: `RegExp` (needs the interpreter's regex engine) and `Loop` (needs the message loop module), `GLOBALS()`.

How it works: the program contains a small proxy that implements the module side of the Concept ABI. A module never
sees the program's values. It gets opaque variable cells and works through the same callbacks it gets from the
interpreter (`GetVariable`, `SetVariable`, the `Invoke` table and the class member callbacks), so the calling convention is
identical. Arguments that are variables, array elements or members are written back when the module assigns to them
(output parameters like `strcpy(dest, src)`). A module that returns an error string stops the program with that message.

Supported `Invoke` operations: variables (create, free, lock, get, set), arrays (create, count, get/set by index and by key,
keys, element variables, `GetFloatList` and friends from `stdlibrary.cpp`), object members (get/set by name,
`GET_CLASS_VARIABLE`), `CREATE_OBJECT` for the classes of the program, constants, buffers and `malloc/realloc/free`,
`PRINT`, command line arguments and thread data. Not supported: calling delegates from a module (`CALL_DELEGATE...`),
classes defined by the module (`DEFINE_CLASS`), workers, green threads, sockets handed to modules and anything that needs
the interpreter itself; those calls return `CANNOT_INVOKE_INTERFACE` to the module. Modules that only compute (strings,
math, encoding, compression, databases that return arrays) work, modules built on callbacks do not.

## Notes

* Memory is reference counted like in the interpreter. A cycle between objects is not freed.
* Arrays are shared on assignment (`b = a` makes both names point to the same array).
* Reading a missing array index gives 0 without creating the element.
* `s += x` on a string that no other variable holds adds the text in place, so building a long string step by step is fast. The left side of
  `+=`, `-=` and so on is read after the right side was evaluated, as in the interpreter.
* An array with 16 or more elements that is searched by text keys gets an index of its keys (6 to 11 bytes for each key). Smaller arrays, and arrays
  used only by position, use no extra memory.
* Numbers are turned into text exactly as the interpreter does (its `dtoa_milo`, shortest round-trip form): `1/3` is `0.3333333333333333`,
  `1000000000000000` stays as written, very large and very small values use `1e21`, `1e-7`.
* Comparing a string with a number follows the left operand, as in the interpreter: a string on the left compares as text
  (`"1.0" == 1` is false, `"10" < 9` is true), a number on the left reads the string as a number (`1 == "1.0"` is true).
* Bit operators (`& | ^ ~ << >>`) work on unsigned 32-bit integers like the interpreter (`~5` is 4294967290, shift counts are modulo 32).
  `%` works on 64-bit integers.
* **Runtime errors** (division by 0, a member or method of something that is not an object, a negative array index, a bad
  operand, a wrong parameter type...) are printed to stderr as `Runtime error: ...` followed by the call stack, and the
  program **goes on**, as in the interpreter: the operation that failed gives 0. `try` / `catch` does not see them (only `throw`
  is caught). When a typed parameter (`function F(number n)`) gets a value of the wrong type, every wrong parameter is reported,
  the function is **not called** and the call gives 0. Only errors that cannot be survived stop the program with exit code 1:
  an exception that nobody catches, out of memory, stack overflow, a module that cannot be loaded.
* A comparison used as a value (`var r = a == b`, `echo a < b`) gives what the class operator returns (`operator ==` may return
  42); in a condition (`if`, `while`, `&&`...) only its truth counts.
* **Array holes.** `a[5] = 6` on an array with two elements leaves elements 2 to 4 empty: they read as 0 and count in `length`,
  but `echo` does not show them (the interpreter does the same). Unlike the interpreter, reading a hole does not turn it into a
  real element, and a read beyond the end does not make the array longer. A serializer asks the array for its elements one
  by one, which creates them as 0, so `BinarizeObject` writes the holes as zeros, exactly like the interpreter (an array that has
  holes is always kept in the general representation, not the numeric one).

## Tests

`tests/sieve.con` is the classic sieve benchmark; like the original it loops forever, stop it with Ctrl+C
(it prints `count: 1899`). It needs the modules `standard.C.time`, `standard.C.casts` and `standard.C.math`.

`make test` builds and runs `tests/test_tree.con` (binary trees), `tests/ops.con` (operators, arrays, classes, loops) and
`tests/delegates.con` (delegates, anonymous functions, properties), comparing the last two with their `.expected` files.

`make test-native CAS=/path/to/cas` builds `tests/modules/testmod.cpp` (a sample module that uses arrays, objects, output
parameters, constants, buffers and errors) and the real `standard.coding.base64`, `standard.C.string` and
`standard.C.math` modules from the CAS sources, then runs `tests/native.con` and `tests/native2.con`
(`native2` ends with a deliberate module error and exit code 1).

## Operator overloading

`operator <sym> (params) { ... }` is supported for the operators the interpreter allows on the left operand:
`=` `+= -= *= /= %= &= ^= |= <<= >>=` `[]` (read only) `+ - * / % << >> < <= > >= == != & ^ | && ||` and unary `! ~ ++ --`.
`++`/`--` use one overload (no parameters) for prefix and postfix. Without an overload `==`/`!=` compare identity, `&&` uses the
truthiness of the right operand, `||` gives 1, `!` gives 0; anything else is a runtime error. `=` calls `operator=` when the variable
holds an object with it (the variable stays the object); `=&` ignores it. `var x = ...` is always a plain assignment.

An operator can take its parameter by reference, `operator =(var p) { ... }`: when the right operand is a variable, a member or an array
element, its new value is stored back there, as for `f(var x)`. Only `operator ||` gets a copy, as in the interpreter.

`obj[i] = value` (also `obj[i] += value`, `obj[i]++`) works through `operator []` as in the interpreter, where the operator returns the
variable itself: when `operator []` returns a member (`return x;`, `return node->Data;`) or an array element (`return data[key];`, created
if missing), the value is stored there; that member may be a property with a setter, and the array may itself be an object with
`operator []`. When it returns a local variable or a computed value, the assignment is lost, like in the interpreter.

## pragma

A line that starts with `pragma` is read whole (no `;`), at the top level, in a class body or in a method. `warnings`, `exceptions`,
`implicit` and `strict` are accepted and ignored; an unknown pragma prints a warning. `pragma used` marks a class that may be created
by a module (for example `UnBinarizeObject`) without a `new` in the code: conceptc always emits and registers every class (modules create
objects through `INVOKE_CREATE_OBJECT` by name), so the class is never dropped. Serializing objects from a module (`BinarizeObject`,
`INVOKE_GET_SERIAL_CLASS`) is not implemented yet.

`[k => v]` and `[k : v]` are the same in array literals; `->` is `.` and `::` is `.` on classes. `delete x` on a variable or member sets it to 0.

## RegExp

`RegExp` (`test`, `exec`, `lastIndex`) and `/pattern/img` literals are built in, with the interpreter's own engine (builtin/regexp.c, ASCII only, as the interpreter's default build). A literal is recognised after an operator (except `)`, `]`, `;`) or a keyword, as in the interpreter. An invalid pattern is a runtime error (printed, the program goes on; the regular expression object then matches nothing).

## Module invoke layer (`INVOKE_*`)

Binary modules call back into the host through `Invoke`. The compiler implements the
full `ModuleLink` set that modules use: variables and arrays, strings (buffer
ensure/resize/reuse), object creation (`CREATE_OBJECT`, `_NOCONSTRUCTOR`, `_2`, `_3`),
member access by name or id, `GET_SERIAL_CLASS` (so `BinarizeObject`/`UnBinarizeObject`/
`SerializeObject` work), delegates (`CALL_DELEGATE` and its thread variants, run
synchronously; `CREATE_DELEGATE`, `COUNT_DELEGATE_PARAMS`), `SORT_ARRAY_BY_KEYS`,
`ARRAY_DELETE`, links/locks, prototype data, globals, sandbox flags, call stack.

Not implemented (return "cannot"): pipes and sockets (`GET_DIRECT_PIPE`,
`GET_PROTO_SOCKET`, pipe fields of `GET_APPLICATION_INFO`), workers and green threads,
`DELEGATE_BYTECODE`, `EXECUTECODE`, `DYNAMIC_INCLUDE`, `DYNAMIC_REMOVE_CLASS`,
`DEFINE_CLASS`, `HIBERNATE`, `RESOLVE`, `CHECK_POINT`.

Classes marked with `pragma used` are always emitted, so a module can instantiate them
by name (for example `UnBinarizeObject`). Serialization writes all members; delegates are
serialized but not restored by `UnBinarizeObject` (same as the interpreter's module).

## `define` (text macros)

`define NAME rest of the line` is a text macro, as in the interpreter: the rest of the line
(it may be code, such as a block or several statements) replaces `NAME` wherever it is
used afterwards, including in other macros and in included files. The replacement is purely
textual (no parentheses are added), so `define M N + 1` makes `M * 2` mean `N + 1 * 2`.
A later `define` of the same name replaces the earlier one.

## Workers

`Worker(class, parameter)` (standard.lib.thread) works: each worker runs the given class of the
same program in its own thread with its own runtime state (call stack, exceptions, module
globals and proto data are per thread; objects are never shared, data goes between
threads as serialized strings, as in the interpreter). An uncaught runtime error ends the
worker only. Workers started from another file (`CreateWorker(..., filename)`) are not
supported by a compiled program. Programs that import binary modules are linked with `-lpthread`.

## `async` / `await`

Works as in the interpreter (Promise objects, `Promise.con`, `__resolve`). `async` before a method
is optional: a function that contains `await` is a coroutine automatically.

- `await x` where `x` is an object of the class `Promise` suspends the running function, and the call of that function returns the Promise it waits for. Any other value is simply the result of `await`.
- `__resolve(promise, value)` (called by `Promise.resolve`) resumes the function: `await` gives `value`. `__resolve(promise, null, error)` (called by `Promise.reject`) throws `error` at the `await` (it can be caught with `try`). An exception that nobody catches after a resume is a runtime error ("Uncaught exception in Promise"). The value returned by a resumed function is dropped.
- An exception thrown before the first `await` goes to the caller as usual.
- Every function with `await` runs on its own stack (ucontext on Linux, fibers on Windows): any control flow, `try`, loops and recursion work across awaits. Several functions that wait for the same promise are all resumed, in order.
- `await` is an operator of the same level as `new`/`typeof`: `await f() ?? []` means `(await f()) ?? []`.
- Not supported: green threads. Anonymous functions do not see the variables of the enclosing function (same as in the interpreter), so use members.

## Speed: typed locals and fast paths

The generated C is optimized for numeric code:

- **Typed locals.** For every function the compiler infers which locals only ever hold numbers. Such a local becomes a C `long long`
  (when every value assigned to it is an integer: literals, `+ -`, `%`, bit operations, comparisons, `++`/`--`) or a `double`
  (when a `*`, `/`, a fractional literal or another double is involved; a product can outgrow 64 bits, so it is always a double). A local stays a general value when it is a parameter, is passed to a function
  or module call (it could be written back by reference), is indexed or used as an object, gets a value of unknown type
  (function result, array element...), is used with `=&`/`delete`, or the function contains `try`.
- **Overflow guard.** An integer that feeds itself through `*`, `<<` or two or more terms (`x = x * 31 + c`, `x += x`, Fibonacci...) is kept as a
  `double`, so values beyond 2^63 behave exactly as in the interpreter. Division by zero and `%` by zero still give the same runtime error (the result is 0).
- **Array fast paths.** `a[i]` with an integer `i` reads and tests the element in place, and `a[i] = number` stores in place when the old element is a number.
- **Memory.** Objects and arrays come from a pool with 8-byte steps, and the cycle collector's registry keeps one pointer per object (the type is in the pointer's low bits) instead of a 12/16 byte value, with small temporary tables. This matters most on 32-bit systems, where an object with two members takes 40 bytes plus 4 for the registry.
- **Cheaper line tracking.** Each function keeps a pointer to its call-stack frame, and statements that cannot fail (typed arithmetic) do not record their line.
  The call stack is now one fixed block of 1M frames ("stack overflow" error beyond that).
- The C is compiled with `-fwrapv`. Set `CONCEPTC_NOTYPES=1` to switch the typed locals off (for comparing results).

On `sieve-benchmark.con` this is about 2.1x faster than before (about 12,000 -> 26,000 iterations/s on the test machine).

## Other language details

- `define NAME` may have an empty body (`define CODE_ENABLED /* enabled */`), and `define CODE_DISABLED //` makes every use of the name (also through
  other defines) comment out the rest of that line.
- `function F();` (no body) is an empty function.
- `finalize()` is the destructor: it runs when the last reference to the object goes away (the object is still usable inside it).
- A call through a delegate (a variable, a field, `a.cb(x)`) passes variables by reference when the called function declares a `var` parameter
  (this is what `httpserver.OnRequest(..., var filename, ..., var data, ...)` needs).
- A variable (member, local or parameter) hides a `define` of the same name inside its class; defines also expand inside `${...}`.
- `delete this;` is accepted (it does nothing: the object is freed with its last reference).

## Garbage collection of cycles

Objects, arrays and delegates are reference counted, and a cycle collector reclaims the cycles that counting cannot (`this.a = this`, two objects pointing at
each other, an array that contains itself, an object holding a delegate to its own method). It runs at `new` and `[...]` when the number of live containers
has doubled since the last run (at least 1000), and once when `Main()` returns. It needs no roots: a container is garbage when all its references come from
other garbage. `finalize()` runs on the objects of a garbage cycle (once), then the cycle is broken and freed.

## override

`override Name;` deletes the member `Name` (function, variable or property) from the class definition: the ones declared before it and the inherited ones.
A member declared after it (`override First; function First() {...}`) replaces it; `function Text(); override Text;` leaves no `Text` in the class.

## Compile-time warnings

Warnings are printed on stderr as `file:line: warning CODE: text (in Class.method)` and never stop the build
(unless `-Werror`). The codes are those of the Concept interpreter where one exists.

| Code | Warning |
|------|---------|
| 10001 | Possibly incorrect assignment: `if (a = 1)`, `while (a = b)`, also inside `&&`, `||`, `!`. Write `if ((a = 1))` when it is intended |
| 10002 | Empty statement as the body of `if`/`else`/`while`/`for` (`if (x);`) |
| 10003 | Local variable declared but never used (a `catch (var exc)` variable is never reported) |
| 10005, 10006 | Unknown pragma / unexpected pragma parameter |
| 10008 | Useless expression (`a;`, `a + b;`, `5;`) |
| 10009 | `define` redefined with a different value |
| 10010 | Variable assigned but its value is never read |
| 10011 | Unreachable code after `return`, `throw`, `break`, `continue` |
| 10012 | Self assignment (`x = x`) |
| 10013 | Division or modulo by a constant zero |
| 10016 | A property is its own getter or setter (`property P { get P }`): the interpreter accepts it but loops when it is used; here using it is a runtime error |

Only with `-Wextra`: 10004 (`define` redefined, same value), 10014 (a `var` hides a member of the class),
10015 (a function returns a value on some paths but not on all of them).

Options: `-w` / `--no-warnings` (off), `-Werror` (warnings are errors), `-Wextra`.
`pragma warnings off` / `pragma warnings on` switch the warnings off and on for the following lines of that file.
A variable passed as `f(var x = ...)` is an output argument, so it counts as used. Embedded built-in classes never warn.

## Typed parameters

```
function foo(number a, string b, array x, delegate d, object o, Animal pet, var number counter, string s = "x")
```

Types: `number`, `string`, `array`, `delegate`, `object` (an instance of any class) or a class name (an instance of that
class or of a subclass). A type is always followed by the parameter name, so a single word is just a name:
`foo(number, string)` has two untyped parameters called `number` and `string`, and `foo(number number)` is a number
named `number`.

* Compile time: an unknown class name (when no binary module is imported), a default value of the wrong type, and
  call arguments whose type is obvious (a literal number/string/array, `function(){}`, `new Class`) are errors when
  the call is resolved by the compiler (`foo(...)`, `this.foo(...)`, `Class::foo(...)`, `new Class(...)`).
* Run time: every argument that is passed is checked when the function starts, which covers delegates, calls on
  other objects and values that are not obvious. The error is a normal runtime error (printed; the function is not called and gives 0):
  `Main.Cls: parameter 1 (a) must be Animal, but object of class Other is given`.
* `null` (the number 0) is accepted for every type except `number`. A parameter that is not passed uses its default
  value and is not checked.

## Compiler speed

The front end (lexing, `define` expansion, parsing, C generation) was optimized without changing the generated C (verified byte-identical on all tests, the CAS sources and a random-macro fuzzer): interned identifiers, hashed symbol/macro tables, lazy and in-place macro expansion, and consecutive `define` lines expanded in a single pass. A 1.4 MB source with 300 defines went from about 55 s to under 0.4 s; the CAS front end is about 4x faster.

## Memory use

For very large programs the compiler keeps its memory small: the tokens of every included file are freed as soon as the file is parsed, syntax tree nodes and names come from block allocations (nodes are smaller, `if`/`for` nodes carry the extra children), the text of each generated method is released after it is written, and the generated methods and declarations are moved to a temporary file once they pass 1 MB (the output is the same; if no temporary file can be made, memory is used instead). A 41 MB program in 30 files needed 2.3 GB before and needs about 0.9 GB now. `CONCEPTC_MEM=1` prints the memory in use after each phase. Splitting a program into several `include` files keeps the peak lower than one very large file, because only one file's tokens exist at a time.

## concept.ini: default include and library paths

When `--include-path` or `--module-path` is not given, `conceptc` reads the same `concept.ini` as the interpreter:

    [Paths]
    Library = "/usr/local/libexec/concept"      ; the default --module-path
    Include = "/usr/local/etc/concept/Include"  ; the default --include-path

Each option is read from the file separately, so `--include-path` on the command line leaves `Library` to the file. A value that starts
with `.` is relative to the directory of the `conceptc` executable (as in the interpreter). The file is looked for, in this order, next to
`conceptc`, in `../etc` of that directory (`<prefix>/bin` and `<prefix>/etc`), then in `/usr/local/etc`, `/usr/etc`, `/etc` (not on Windows)
and in the current directory. The file is read like the interpreter reads it: `;` starts a comment, quote marks are removed, blanks around
the value are dropped. `CONCEPT_INCLUDE_PATH` and `CONCEPT_MODULE_PATH` still work as before.

## Windows icon

A program built with `--os windows` gets an icon. It is taken, in this order, from: `--icon FILE` (an `.ico` file, or a program such as
`runsafe` that has an icon), the `runsafe` that is in the directory of `concept.ini` or of `conceptc`, then `conceptc.ico` next to
`conceptc`. `--no-icon` leaves it out. The compiler does not need `windres`: it writes the resource itself as a small object file that the
C compiler links into the program (amd64, i386, arm and arm64). All the sizes of the icon are kept.

## Properties with a member as the setter

`property p { get a, set a }`: the getter and the setter may each be a member or a method. Assigning a property whose setter is a member
stores the value in that member (no method is called). Errors about a class are reported with the file of the class, not the main file.

## Big programs: --max-c-size

`--max-c-size SIZE` cuts the generated C in several files, for programs that are too big for the C compiler (a 176 MB C file can need more
memory than a 32 bit compiler has). `SIZE` is in bytes, or with `k`, `m` or `g` (`--max-c-size 4m`). Without the option the output is one C file.

    conceptc --max-c-size 4m -o prog prog.con      # prog.1.c, prog.2.c ... and prog.h are compiled one by one, then linked
    conceptc -S --max-c-size 4m -o prog.c prog.con # only writes prog.1.c, prog.2.c ... and prog.h

The runtime goes in `<out>.h`. The code is cut in pieces (a method, the allocator or the initializer of a class) that are packed in
`<out>.1.c`, `<out>.2.c` ... so that no file is bigger than `SIZE` (a single method that is bigger than `SIZE` gets a file of its own). A file
declares only what it uses from the others, so its size does not depend on the size of the program. With a program, the files are compiled
one at a time (the C compiler needs memory for one file), the objects are linked (through a response file when there are many), and the
C files are deleted unless `--keep-c` is given. The program is the same as without the option; `make test-split` runs all the tests in
this mode.

### Very big methods: --max-func-size

A single method can be too big for the C compiler even when the files are small (a generated window with thousands of controls can make
10 MB of C in one function, and the compiler cannot split a function between files). With `--max-c-size`, a method whose C is bigger than
`--max-func-size` (default: 1/16 of `--max-c-size`, from 32k to 256k; it can also be given alone, with or without `--max-c-size`) is cut in
several functions: its local variables move to a struct, the statements of its top level are packed in functions
`m_<class>_<method>__p<k>` of about that size, and the method calls them in order. The cut is made between statements of the top level of the
method, so a statement that is a single huge block (a `for` with thousands of statements inside) stays in one piece, and a statement that
contains `return` stays in the method. Methods with `try` or `await` are not cut. The locals of a cut method live in memory, so it is a bit
slower: it only applies to methods that are bigger than the limit.

## Regular expressions and Unicode

`RegExp` works on UTF-8 text: `.` and character classes match whole characters (including those outside the BMP), `\uXXXX`, surrogate
pairs and `\u{1F600}` are accepted, and `i` (ignore case) folds Latin (Romanian included), Greek, Cyrillic, Armenian and fullwidth
letters. `\w`, `\W` and `\b` treat letters of any alphabet as word characters (so `\w+` matches `țară`), and `\s` includes the Unicode
spaces. Text that is not valid UTF-8 is read byte by byte. `\d` stays `0-9`. Offsets such as `lastIndex` are in bytes.
