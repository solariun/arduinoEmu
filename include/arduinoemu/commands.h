// arduinoEmu - gdb's commands on a Session: the language of edb's command line, of the Debug Console in VS Code
// (through the DAP server) and of gdb's "monitor" (through the GDB server). One interpreter, so a command
// behaves the same wherever it is typed.
//
// execute() runs one line and returns its output. A command that runs the firmware (continue, step, next, ...)
// only starts the run (run_started() is then true): the front end advances the session and, when it stops,
// prints stop_text().
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_COMMANDS_H
#define ARDUINOEMU_COMMANDS_H

#include <string>
#include <vector>

#include "arduinoemu/session.h"

namespace arduinoemu {

class Commands {
public:
    explicit Commands(Session &s) : S(s) {}

    // Runs one command line. false when the command was "quit" (or "kill" for a front end that ends on it).
    bool execute(const std::string &line, std::string &out);
    bool run_started() const { return started; }
    int run_count() const { return repeat; }          // "step 3": the front end repeats the run this many times
    // What gdb prints when the program stops: the reason, the place, the source line, the displays.
    std::string stop_text(const StopInfo &st);
    int frame = 0;                                     // the selected frame (frame, up, down)
    // A remote client (gdb's monitor) may not touch this machine's files, nor switch the board under the front end:
    // file, source, directory and board are refused
    bool host_files = true;
    std::string last_line;                             // an empty line repeats it (step, next, ...)
    std::vector<std::string> help_topics() const;      // every command name

    static std::string strip_rich(const std::string &s);   // Graphicx markup to plain text

private:
    Session &S;
    bool started = false;
    int repeat = 1;
    int history = 0;                                   // $1, $2, ... of print
    struct Display { int id; std::string expr, fmt; };
    std::vector<Display> displays;
    int next_display = 1;
    int list_file = -1, list_line = 0;                 // where "list" goes on
    uint32_t last_stop_func = 0xFFFFFFFFu;

    bool start_run(Session::RunKind k, std::string &out, uint32_t addr = 0);
    std::string format_value(const VarItem &v, const std::string &fmt);
    std::string frame_line(const StackFrame &f, bool with_pc);
    std::string frame_args(const StackFrame &f);       // pin=0, n=3
    static std::string plain_name(const std::string &f);
    bool mid_line(uint32_t pc) const;
    std::string source_line(const std::string &file, int line);
    bool parse_location(const std::string &spec, uint32_t &addr, std::string &err);
    bool parse_number(const std::string &s, int64_t &v, std::string &err, int frame_for_expr = 0);
    void list_around(int file, int line, std::string &out);
    std::string info(const std::string &what, const std::string &arg);
    std::string registers(const std::string &names, bool all);
    std::string examine(const std::string &fmt, const std::string &arg);
    std::string breakpoints_table();
    std::string pins_table();
    int pin_index(const std::string &name) const;
};

std::string c_unescape(const std::string &s);          // "a\n\x41" -> the bytes; quotes around it removed

} // namespace arduinoemu

#endif
