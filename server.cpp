// ======================= TIME-TRAVEL DEBUGGER - SERVER TEMPLATE =======================

// Pipeline this file implements, top to bottom:
//   0. Receive  -- stream the client's .trace bytes straight to source.bin on disk
//   1. Pass 0X0   -- validity check (FUNC/FUNC_END matching)
//   2. Pass 0X1   -- resolve(): copy EVERY source line into resolve.bin as [offset][size][string], then patch CALL targets.
//   3. Pass 0X2   -- execute resolve.bin: tokenize ONE line at a time, update the call stack, take a snapshot -> Timeline
//   4. Pass 0X3   -- serialize Timeline -> session.tdbg(header + snapshot records + dense index)


#include <iostream>
#include <string>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <sys/socket.h>
#include <cstdint>
#include <cstdio>
#include "helper.h"
using namespace std;

// ---- Constants ----
const int32_t MAX_FUNCS = 128;
const int32_t MAX_TOKENS = MAX_VARS_PER_FRAME + 2; // kW + func_name + upto 16 params/args
const int32_t MAX_PATCHES = MAX_FUNCS * 4;
const uint64_t MAX_SOURCE_BYTES = 15ULL * 1024 * 1024; // sanity cap on the declared file length

// ---- Custom data structures

// Stack: back the live Call Stack during execution
template <typename T>
class Stack
{
    struct Node
    {
        T data;
        Node* next;
    };
    Node* top;
    int32_t count;

public:
    // Implement these functions:
    Stack()
    { // initialize the stack
        top = nullptr;
        count = 0;
    }
    // delete remaining nodes
    ~Stack()
    {
        while (!isEmpty())
        {
            pop();
        }
    }
    void push(const T& val)
    {

        // pushes the value on the stack if max limit is not reached yet.
        if (count >= MAX_STACK_DEPTH)
        {
            return;
        }
        Node* new_node = new Node;
        new_node->data = val;
        new_node->next = top;
        top = new_node;
        count++;
    }
    T pop()
    {
        // pop the top value on the stack
        if (isEmpty())
        {
            return T();
        }
        Node* old_top = top;
        T top_value = old_top->data;
        top = old_top->next;
        delete old_top;
        count--;
        return top_value;
    }
    T& peek()
    {
        // returns the top value on the stack
        return top->data;
    }
    bool isEmpty()
    {
        return top == nullptr;
    }
    int32_t depth()
    {
        return count;
    }
    int32_t snapshot_into(T out[], int32_t maxLen)
    {
        // copies every frame, top to bottom in the array given as a parameter
        // this is what buildSnapshot() call, returns count written
        int32_t written = 0;
        Node* current = top;
        while (current != nullptr)
        {
            if (written == maxLen)
            {
                return written;
            }
            out[written] = current->data;
            written++;
            current = current->next;
        }
        return written;
    }
};


// Timeline : doubly linked list of Snapshots
struct Snapshot; // fwd declaration;
struct TimelineNode
{
    Snapshot* data;
    TimelineNode* next;
    TimelineNode* prev;
};
class Timeline
{
    TimelineNode* head, * tail;
    int32_t stepCount;

public:
    // Implement these functions
    Timeline()
    {
        head = nullptr;
        tail = nullptr;
        stepCount = 0;
    }
    ~Timeline();
    void record(Snapshot* s)
    {
        // add record in the timeline
        TimelineNode* new_node = new TimelineNode;
        new_node->data = s;
        new_node->next = nullptr;
        new_node->prev = tail;
        if (tail == nullptr)
        {
            head = new_node;
        }
        else
        {
            tail->next = new_node;
        }
        tail = new_node;
        stepCount++;
    }
    TimelineNode* begin()
    {
        return head;
    }
    int32_t getStepCount()
    {
        return stepCount;
    }
};

// free all snapshots and nodes
Timeline::~Timeline()
{
    TimelineNode* current = head;
    while (current != nullptr)
    {
        TimelineNode* next_node = current->next;
        delete current->data;
        delete current;
        current = next_node;
    }
}
void writeHeader(FILE* f, const TTDBHeader& h)
{
    fwrite(h.magic, 1, 4, f);
    fwrite(&h.version, sizeof(int32_t), 1, f);

    // placeholder for other two data members
    fwrite(&h.stepCount, sizeof(int32_t), 1, f);
    fwrite(&h.indexOffset, sizeof(int64_t), 1, f);
}

// PASS 0x0: READING source.bin + VALIDITY CHECK
bool readSourceLine(ifstream& in, string& out)
{
    // reads the next nonblank line
    while (getline(in, out))
    {
        // remove \r from windows files
        if (!out.empty() && out.back() == '\r')
        {
            out.pop_back();
        }
        stringstream line_stream(out);
        string word;
        if (line_stream >> word)
        {
            // skip comment lines
            if (word.substr(0, 2) != "//")
            {
                return true;
            }
        }
    }
    return false;
}
string firstWord(const string& line)
{
    // returns first word from the input string
    stringstream line_stream(line);
    string word;
    line_stream >> word;
    return word;
}
string secondWord(const string& line)
{
    // returns the second word
    stringstream line_stream(line);
    string first;
    string second;
    line_stream >> first;
    line_stream >> second;
    return second;
}
bool validateProgram(const char* sourcePath)
{
    // for each func defined there should be exactly one func_end and no nested funcs allowed - 
    ifstream source_file(sourcePath);
    if (!source_file.is_open())
    {
        cout << "Error: could not open " << sourcePath << endl;
        return false;
    }

    // holds the open func, popped at func_end
    Stack<string> func_stack;
    string line;
    while (readSourceLine(source_file, line))
    {
        string keyword = firstWord(line);
        if (keyword == "func")
        {
            string func_name = secondWord(line);
            if (func_name.empty())
            {
                cout << "Error: func has no name" << endl;
                return false;
            }
            // a func is already open, so this is nested
            if (!func_stack.isEmpty())
            {
                cout << "Error: func " << func_name << " is inside func " << func_stack.peek() << endl;
                return false;
            }
            func_stack.push(func_name);
        }
        else if (keyword == "func_end")
        {
            if (func_stack.isEmpty())
            {
                cout << "Error: func_end without a func" << endl;
                return false;
            }
            func_stack.pop();
        }
        else
        {
            if (func_stack.isEmpty())
            {
                cout << "Error: instruction outside a function: " << line << endl;
                return false;
            }
        }
    }

    if (!func_stack.isEmpty())
    {
        cout << "Error: func " << func_stack.peek() << " has no func_end" << endl;
        return false;
    }
    return true;
}

// PASS 0x1: RESOLVE() -> resolve.bin
int64_t writeResolveRecord(FILE* f, int64_t offsetField, const string& text)
{
    // writes one [offset(8B)][size(4B)][string] record at the current file position
    // returns this record's own starting byte position
    int64_t record_start = ftell(f);
    int32_t string_size = text.size();
    fwrite(&offsetField, sizeof(int64_t), 1, f);
    fwrite(&string_size, sizeof(int32_t), 1, f);
    fwrite(text.c_str(), 1, string_size, f);
    return record_start;
}
int64_t readResolveRecord(FILE* f, string& outText)
{
    // reads one record at the current position and advances past it, returns the offset field - the raw line text comes back untouched in outText.
    int64_t offset_field = 0;
    int32_t string_size = 0;
    if (fread(&offset_field, sizeof(int64_t), 1, f) != 1)
    {
        return -1;
    }
    if (fread(&string_size, sizeof(int32_t), 1, f) != 1)
    {
        return -1;
    }
    outText.resize(string_size);
    if (fread(&outText[0], 1, string_size, f) != (size_t)string_size)
    {
        return -1;
    }
    return offset_field;
}
// returns func offset, -1 if not found
int64_t find_function(FuncEntry func_array[], int32_t func_count, const string& func_name)
{
    for (int32_t i = 0; i < func_count; i++)
    {
        if (func_array[i].funcName == func_name)
        {
            return func_array[i].byteOffsetInResolveBin;
        }
    }
    return -1;
}
int64_t resolveProgram(const char* sourcePath, const char* resolveBinPath)
{
    FuncEntry funcArray[MAX_FUNCS];
    int32_t funcCount = 0;
    PendingPatch patches[MAX_PATCHES];
    int32_t patchCount = 0;
    // Every source line becomes one record holding the raw line, as-is.
    // resolve() only PEEKS at the leading word(s) -- enough to spot FUNC
    // (remember its position) and CALL (remember which function it needs
    // and where its offset field sits).
    // Once the whole file is written, every CALL's offset field is patched
    // with its target's position. Patching happens after the full write
    // Returns the byte offset of main's FUNC header record.
    // if there is no main return the error 
    ifstream source_file(sourcePath);
    if (!source_file.is_open())
    {
        cout << "Error: could not open " << sourcePath << endl;
        return -1;
    }
    FILE* resolve_file = fopen(resolveBinPath, "wb");
    if (resolve_file == nullptr)
    {
        cout << "Error: could not create " << resolveBinPath << endl;
        return -1;
    }

    string line;
    int64_t offset = 0;
    while (readSourceLine(source_file, line))
    {
        int64_t record_start = writeResolveRecord(resolve_file, offset, line);
        string keyword = firstWord(line);
        string func_name = secondWord(line);

        if (keyword == "func")
        {
            if (find_function(funcArray, funcCount, func_name) != -1)
            {
                cout << "Error: func " << func_name << " is defined twice" << endl;
                fclose(resolve_file);
                return -1;
            }
            if (funcCount == MAX_FUNCS)
            {
                cout << "Error: too many functions" << endl;
                fclose(resolve_file);
                return -1;
            }
            funcArray[funcCount].funcName = func_name;
            funcArray[funcCount].byteOffsetInResolveBin = record_start;
            funcCount++;
        }
        else if (keyword == "call")
        {
            if (patchCount == MAX_PATCHES)
            {
                cout << "Error: too many call instructions" << endl;
                fclose(resolve_file);
                return -1;
            }
            // target not known yet, patch later
            patches[patchCount].byteOffsetOfOffsetField = record_start;
            patches[patchCount].targetFuncName = func_name;
            patchCount++;
        }
        // offset of next record
        offset = offset + 8 + 4 + line.size();
    }

    // write the real offset in each call
    for (int32_t i = 0; i < patchCount; i++)
    {
        int64_t target_offset = find_function(funcArray, funcCount, patches[i].targetFuncName);
        if (target_offset == -1)
        {
            cout << "Error: call to undefined function " << patches[i].targetFuncName << endl;
            fclose(resolve_file);
            return -1;
        }
        fseek(resolve_file, patches[i].byteOffsetOfOffsetField, SEEK_SET);
        fwrite(&target_offset, sizeof(int64_t), 1, resolve_file);
    }
    fclose(resolve_file);

    int64_t main_offset = find_function(funcArray, funcCount, "main");
    if (main_offset == -1)
    {
        cout << "Error: main function not found" << endl;
    }
    return main_offset;
}

// PASS 0x2: EXECUTION (tokenization happens here)
enum TokenType
{
    KEYWORD,
    IDENTIFIER,
    PARAM
};
struct Token
{
    TokenType type;
    string text;
};
int32_t tokenizeLine(const string& line, Token tokens[], int32_t maxTokens)
{
    // first word is always a instruction keyword
    // instruction set = [func, func_end, call, set, add, sub, mul and div]
    // next word is identifier like name of a function, variable name
    // after identifier all are the params/arg, space separated
    stringstream line_stream(line);
    string word;
    int32_t token_count = 0;
    while (line_stream >> word)
    {
        if (token_count == maxTokens)
        {
            return -1;
        }
        if (token_count == 0)
        {
            tokens[token_count].type = KEYWORD;
        }
        else if (token_count == 1)
        {
            tokens[token_count].type = IDENTIFIER;
        }
        else
        {
            tokens[token_count].type = PARAM;
        }
        tokens[token_count].text = word;
        token_count++;
    }
    return token_count;
}
Snapshot* buildSnapshot(Stack<Frame>& callStack)
{
    // build the snapshot based on the callStack given
    Snapshot* new_snapshot = new Snapshot;
    new_snapshot->stackDepth = callStack.snapshot_into(new_snapshot->callStack, MAX_STACK_DEPTH);
    return new_snapshot;
}
// search params first, then locals
Variable* find_variable(Frame& frame, const string& name)
{
    for (int32_t i = 0; i < frame.argc; i++)
    {
        if (frame.argv[i].name == name)
        {
            return &frame.argv[i];
        }
    }
    for (int32_t i = 0; i < frame.localCount; i++)
    {
        if (frame.locals[i].name == name)
        {
            return &frame.locals[i];
        }
    }
    return nullptr;
}
// string to int, false if not valid
bool read_number(const string& word, int32_t& number)
{
    int32_t start = 0;
    if (word[0] == '-')
    {
        start = 1;
    }
    int32_t length = word.size();
    if (start == length)
    {
        return false;
    }

    int64_t result = 0;
    for (int32_t i = start; i < length; i++)
    {
        if (word[i] < '0' || word[i] > '9')
        {
            return false;
        }
        result = result * 10 + (word[i] - '0');
        if (result > 2147483648LL)
        {
            return false;
        }
    }
    if (start == 1)
    {
        result = -result;
    }
    if (result > 2147483647LL)
    {
        return false;
    }
    number = result;
    return true;
}
// word can be a number or a variable
bool get_value(Frame& frame, const string& word, int32_t& value)
{
    if (read_number(word, value))
    {
        return true;
    }
    Variable* variable = find_variable(frame, word);
    if (variable == nullptr)
    {
        cout << "Error: " << word << " is not a variable or a valid number" << endl;
        return false;
    }
    value = variable->value;
    return true;
}
bool execute_set(Frame& frame, Token tokens[], int32_t token_count)
{
    if (token_count != 3)
    {
        cout << "Error: set needs a variable and a value" << endl;
        return false;
    }
    string name = tokens[1].text;
    int32_t number = 0;
    if (read_number(name, number))
    {
        cout << "Error: a number can not be a variable name" << endl;
        return false;
    }
    int32_t value = 0;
    if (!get_value(frame, tokens[2].text, value))
    {
        return false;
    }

    Variable* variable = find_variable(frame, name);
    // already exists, just change the value
    if (variable != nullptr)
    {
        variable->value = value;
        return true;
    }
    if (frame.localCount == MAX_VARS_PER_FRAME)
    {
        cout << "Error: too many variables in func " << frame.func_name << endl;
        return false;
    }
    // make a new local variable
    frame.locals[frame.localCount].name = name;
    frame.locals[frame.localCount].value = value;
    frame.localCount++;
    return true;
}
bool execute_math(Frame& frame, Token tokens[], int32_t token_count)
{
    string keyword = tokens[0].text;
    if (token_count != 3)
    {
        cout << "Error: " << keyword << " needs two operands" << endl;
        return false;
    }
    Variable* variable = find_variable(frame, tokens[1].text);
    if (variable == nullptr)
    {
        cout << "Error: variable " << tokens[1].text << " is not defined" << endl;
        return false;
    }
    int32_t second_value = 0;
    if (!get_value(frame, tokens[2].text, second_value))
    {
        return false;
    }

    // int64 to avoid overflow
    int64_t result = variable->value;
    if (keyword == "add")
    {
        result = result + second_value;
    }
    else if (keyword == "sub")
    {
        result = result - second_value;
    }
    else if (keyword == "mul")
    {
        result = result * second_value;
    }
    else
    {
        if (second_value == 0)
        {
            cout << "Error: division by zero" << endl;
            return false;
        }
        result = result / second_value;
    }
    variable->value = (int32_t)result;
    return true;
}
bool execute_call(FILE* resolve_file, int64_t call_offset, int64_t target_offset, Token tokens[], int32_t token_count, Stack<Frame>& call_stack)
{
    if (call_stack.depth() == MAX_STACK_DEPTH)
    {
        cout << "Error: stack overflow" << endl;
        return false;
    }

    string func_line;
    Token func_tokens[MAX_TOKENS];
    // jump to the func line
    fseek(resolve_file, target_offset, SEEK_SET);
    readResolveRecord(resolve_file, func_line);
    int32_t func_token_count = tokenizeLine(func_line, func_tokens, MAX_TOKENS);
    if (func_token_count == -1)
    {
        cout << "Error: func " << tokens[1].text << " has more than " << MAX_VARS_PER_FRAME << " params" << endl;
        return false;
    }
    if (func_token_count != token_count)
    {
        cout << "Error: wrong number of arguments for func " << tokens[1].text << endl;
        return false;
    }

    Frame& caller_frame = call_stack.peek();
    Frame new_frame = {};
    new_frame.func_name = func_tokens[1].text;
    new_frame.argc = token_count - 2;
    // save the call line to return here
    new_frame.returnLine = (int32_t)call_offset;
    // copy caller values into params
    for (int32_t i = 0; i < new_frame.argc; i++)
    {
        new_frame.argv[i].name = func_tokens[i + 2].text;
        if (!get_value(caller_frame, tokens[i + 2].text, new_frame.argv[i].value))
        {
            return false;
        }
    }
    call_stack.push(new_frame);
    return true;
}
void execute_func_end(FILE* resolve_file, Stack<Frame>& call_stack)
{
    Frame finished_frame = call_stack.pop();
    if (call_stack.isEmpty())
    {
        return;
    }

    string call_line;
    Token call_tokens[MAX_TOKENS];
    // read call line again to get arg names
    fseek(resolve_file, finished_frame.returnLine, SEEK_SET);
    readResolveRecord(resolve_file, call_line);
    tokenizeLine(call_line, call_tokens, MAX_TOKENS);

    Frame& caller_frame = call_stack.peek();
    Variable* caller_vars[MAX_VARS_PER_FRAME];
    int32_t old_values[MAX_VARS_PER_FRAME];
    for (int32_t i = 0; i < finished_frame.argc; i++)
    {
        caller_vars[i] = find_variable(caller_frame, call_tokens[i + 2].text);
        if (caller_vars[i] != nullptr)
        {
            old_values[i] = caller_vars[i]->value;
        }
    }
    // copy changed params back to caller
    for (int32_t i = 0; i < finished_frame.argc; i++)
    {
        if (caller_vars[i] != nullptr)
        {
            if (finished_frame.argv[i].value != old_values[i])
            {
                caller_vars[i]->value = finished_frame.argv[i].value;
            }
        }
    }
}
void executeProgram(const char* resolveBinPath, int64_t mainOffset, Timeline& timeline)
{
    // initialize the call stack
    // make the main frame
    // push main frame on the call stack

    // implementation:
    // execute line by line, and according to the keyword perform action
    FILE* resolve_file = fopen(resolveBinPath, "rb");
    if (resolve_file == nullptr)
    {
        cout << "Error: could not open " << resolveBinPath << endl;
        return;
    }

    string line;
    Token tokens[MAX_TOKENS];
    fseek(resolve_file, mainOffset, SEEK_SET);
    readResolveRecord(resolve_file, line);

    Stack<Frame> call_stack;
    Frame main_frame = {};
    main_frame.func_name = "main";
    main_frame.returnLine = -1;
    call_stack.push(main_frame);
    timeline.record(buildSnapshot(call_stack));

    // run until main ends
    while (!call_stack.isEmpty())
    {
        int64_t line_offset = ftell(resolve_file);
        int64_t offset_field = readResolveRecord(resolve_file, line);
        int32_t token_count = tokenizeLine(line, tokens, MAX_TOKENS);
        string keyword = tokens[0].text;
        bool success = true;

        if (token_count == -1)
        {
            cout << "Error: more than " << MAX_VARS_PER_FRAME << " params" << endl;
            success = false;
        }
        else if (keyword == "set")
        {
            success = execute_set(call_stack.peek(), tokens, token_count);
        }
        else if (keyword == "add" || keyword == "sub" || keyword == "mul" || keyword == "div")
        {
            success = execute_math(call_stack.peek(), tokens, token_count);
        }
        else if (keyword == "call")
        {
            success = execute_call(resolve_file, line_offset, offset_field, tokens, token_count, call_stack);
        }
        else if (keyword == "func_end")
        {
            execute_func_end(resolve_file, call_stack);
        }
        else
        {
            cout << "Error: unknown instruction " << keyword << endl;
            success = false;
        }

        if (!success)
        {
            cout << "Execution stopped at: " << line << endl;
            fclose(resolve_file);
            return;
        }
        // snapshot after each line
        timeline.record(buildSnapshot(call_stack));
    }
    fclose(resolve_file);
}

// PASS 0x3: SERIALIZE TIMELINE
// size first, then text
void write_string(FILE* f, const string& text)
{
    int32_t string_size = text.size();
    fwrite(&string_size, sizeof(int32_t), 1, f);
    fwrite(text.c_str(), 1, string_size, f);
}
void write_variables(FILE* f, const Variable variables[], int32_t variable_count)
{
    fwrite(&variable_count, sizeof(int32_t), 1, f);
    for (int32_t i = 0; i < variable_count; i++)
    {
        write_string(f, variables[i].name);
        fwrite(&variables[i].value, sizeof(int32_t), 1, f);
    }
}
void write_snapshot(FILE* f, const Snapshot& snapshot)
{
    fwrite(&snapshot.stackDepth, sizeof(int32_t), 1, f);
    for (int32_t i = 0; i < snapshot.stackDepth; i++)
    {
        const Frame& frame = snapshot.callStack[i];
        write_string(f, frame.func_name);
        write_variables(f, frame.argv, frame.argc);
        fwrite(&frame.returnLine, sizeof(int32_t), 1, f);
        write_variables(f, frame.locals, frame.localCount);
    }
}
void writeTdbg(Timeline& timeline, const char* tdbgPath)
{
    // placeholder for header
    // index array of the size of stepcount from the timeline
    // placing each snapshot in the file while maintaining the index(starting point of each nth snapshot)
    // after timeline add the index array i the file
    // update the header
    FILE* tdbg_file = fopen(tdbgPath, "wb");
    if (tdbg_file == nullptr)
    {
        cout << "Error: could not create " << tdbgPath << endl;
        return;
    }

    TTDBHeader header = { { 'T', 'T', 'D', 'B' }, 1, timeline.getStepCount(), 0 };
    writeHeader(tdbg_file, header);

    int64_t* index_array = new int64_t[header.stepCount];
    int32_t step = 0;
    TimelineNode* current = timeline.begin();
    while (current != nullptr)
    {
        // where this snapshot starts in the file
        index_array[step] = ftell(tdbg_file);
        write_snapshot(tdbg_file, *current->data);
        step++;
        current = current->next;
    }

    header.indexOffset = ftell(tdbg_file);
    fwrite(index_array, sizeof(int64_t), header.stepCount, tdbg_file);
    delete[] index_array;

    // indexOffset is known now, write header again
    fseek(tdbg_file, 0, SEEK_SET);
    writeHeader(tdbg_file, header);
    fclose(tdbg_file);
}
bool runAllPasses()
{
    if (!validateProgram("source.bin"))
    {
        return false;
    }

    int64_t mainOffset = resolveProgram("source.bin", "resolve.bin");
    if (mainOffset == -1)
    {
        return false;
    }

    Timeline timeline;
    executeProgram("resolve.bin", mainOffset, timeline);

    writeTdbg(timeline, "session.tdbg");
    return true;
}
void serveOneClient(int sock)
{
    string oops;
    if (receiveMessage(sock, "source.bin", oops) != 0)
    {
        sendError(sock, "upload checksum mismatch");
        return;
    }

    // catch the cout errors in a string
    stringstream caught;
    streambuf* screen = cout.rdbuf(caught.rdbuf());
    bool ok = runAllPasses();
    cout.rdbuf(screen);
    cout << caught.str() << flush;

    if (ok)
    {
        sendFile(sock, "session.tdbg");
    }
    else
    {
        // send an error response instead of a .tdbg file
        caught >> oops; // skip the word "Error:"
        getline(caught >> ws, oops);
        sendError(sock, oops);
    }
}
// main section
int32_t main(int argc, char* argv[])
{
    int port = 5001;
    if (argc == 2)
    {
        port = atoi(argv[1]);
    }
    int listen_sock = createListenSocket(port);
    while (true)
    {
        int sock = accept(listen_sock, nullptr, nullptr);
        if (sock == -1)
        {
            continue;
        }
        setTimeout(sock, SOCKET_TIMEOUT_SEC);
        serveOneClient(sock);
        closeNicely(sock);
    }
    return 0;
}