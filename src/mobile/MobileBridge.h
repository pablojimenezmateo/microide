#pragma once

#include <stddef.h>

#define MI_EXPORT __attribute__((visibility("default")))

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*MiTransform)(void* context, const unsigned char* input, size_t input_size, unsigned char** output,
                           size_t* output_size);

MI_EXPORT char* mi_hosts_list(const char* hosts_path);
MI_EXPORT char* mi_hosts_put(const char* hosts_path, const char* host_json);
MI_EXPORT char* mi_hosts_remove(const char* hosts_path, const char* host_id);
MI_EXPORT char* mi_hosts_pin(const char* hosts_path, const char* host_id, const char* hop, const char* fingerprint);
MI_EXPORT char* mi_hosts_forget_key(const char* hosts_path, const char* host_id, const char* hop);

MI_EXPORT char* mi_keys_create(const char* keys_dir, const char* kind, const char* keystore_key, MiTransform wrap,
                               void* wrap_context);
MI_EXPORT char* mi_keys_rewrap(const char* keys_dir, const char* kind, MiTransform unwrap, void* unwrap_context,
                               const char* new_keystore_key, MiTransform wrap, void* wrap_context);
MI_EXPORT char* mi_keys_list(const char* keys_dir);
MI_EXPORT char* mi_authorized_keys(const char* keys_dir, const char* device_name);
MI_EXPORT char* mi_jump_authorized_keys(const char* hosts_path, const char* keys_dir, const char* host_id,
                                        const char* device_name);

MI_EXPORT char* mi_key_check(const char* hosts_path, const char* keys_dir, const char* host_id, const char* kind,
                   MiTransform unwrap, void* unwrap_context);

typedef struct MiLink MiLink;

MI_EXPORT char* mi_link_open(const char* hosts_path, const char* keys_dir, const char* host_id, MiTransform unwrap,
                             void* unwrap_context, MiLink** link);
MI_EXPORT void mi_link_connect(MiLink* link);
MI_EXPORT void mi_link_stop(MiLink* link);
MI_EXPORT void mi_link_close(MiLink* link);
MI_EXPORT int mi_link_wake_fd(MiLink* link);
MI_EXPORT char* mi_link_status(MiLink* link);
MI_EXPORT char* mi_link_terminals(MiLink* link);
MI_EXPORT char* mi_link_folders(MiLink* link);

typedef struct MiNotes MiNotes;

MI_EXPORT char* mi_notes_open(const char* files_dir, const char* device_name, MiNotes** notes);
MI_EXPORT char* mi_notes_link(MiNotes* notes, const char* hosts_path, const char* keys_dir,
                              MiTransform unwrap, void* unwrap_context);
MI_EXPORT void mi_notes_unlink(MiNotes* notes);
MI_EXPORT void mi_notes_close(MiNotes* notes);
MI_EXPORT int mi_notes_wake_fd(MiNotes* notes);
MI_EXPORT char* mi_notes_status(MiNotes* notes);
MI_EXPORT void mi_notes_sync(MiNotes* notes);
MI_EXPORT void mi_notes_sync_under(MiNotes* notes, int in_background, int on_wifi);
MI_EXPORT void mi_notes_keep_held_deletes(MiNotes* notes);
MI_EXPORT void mi_notes_approve_held_deletes(MiNotes* notes);
MI_EXPORT char* mi_notes_list(MiNotes* notes, const char* folder);
MI_EXPORT char* mi_notes_folders(MiNotes* notes);
MI_EXPORT char* mi_notes_find(MiNotes* notes, const char* query);
MI_EXPORT char* mi_notes_create(MiNotes* notes, const char* folder, const char* name);
MI_EXPORT char* mi_notes_create_folder(MiNotes* notes, const char* parent, const char* name);
MI_EXPORT char* mi_notes_rename(MiNotes* notes, const char* path, const char* new_name);
MI_EXPORT char* mi_notes_move(MiNotes* notes, const char* path, const char* destination);
MI_EXPORT char* mi_notes_delete(MiNotes* notes, const char* path);
MI_EXPORT char* mi_notes_deleted(MiNotes* notes);
MI_EXPORT char* mi_notes_restore(MiNotes* notes, const char* id);
MI_EXPORT char* mi_notes_read(MiNotes* notes, const char* path);
MI_EXPORT char* mi_notes_attach(MiNotes* notes, const char* note, const char* source, const char* name);
typedef struct MiNoteText {
  const char* bytes;
  size_t size;
} MiNoteText;

MI_EXPORT char* mi_notes_append(MiNotes* notes, const char* path, MiNoteText text);
MI_EXPORT char* mi_notes_save(MiNotes* notes, const char* path, MiNoteText base, MiNoteText text);
MI_EXPORT char* mi_notes_toggle_task(MiNotes* notes, const char* path, int line, MiNoteText shown);

MI_EXPORT void mi_free(char* text);

typedef struct MiTerminal MiTerminal;

MI_EXPORT MiTerminal* mi_terminal_open_recording(const char* recording_path, const char* shell_path,
                                                 const char* after, int rows, int columns,
                                                 int prefetch_lines);
MI_EXPORT MiTerminal* mi_terminal_attach(MiLink* link, long long handle, int rows, int columns);
MI_EXPORT MiTerminal* mi_terminal_start(MiLink* link, const char* root, const char* command, int rows, int columns);
MI_EXPORT int mi_terminal_end(MiTerminal* terminal);
MI_EXPORT void mi_terminal_close(MiTerminal* terminal);
MI_EXPORT int mi_terminal_wake_fd(MiTerminal* terminal);
MI_EXPORT void mi_terminal_set_palette(MiTerminal* terminal, const unsigned int* argb, size_t count);
MI_EXPORT void mi_terminal_resize(MiTerminal* terminal, int rows, int columns);
MI_EXPORT void mi_terminal_repaint(MiTerminal* terminal);
MI_EXPORT void mi_terminal_scroll(MiTerminal* terminal, int rows_toward_older);
MI_EXPORT int mi_terminal_frame(MiTerminal* terminal);
MI_EXPORT int* mi_terminal_ops(MiTerminal* terminal, size_t* count);
MI_EXPORT unsigned short* mi_terminal_text(MiTerminal* terminal, size_t* count);
MI_EXPORT int mi_terminal_key(MiTerminal* terminal, int keycode, int meta_state, int unicode, int base);
MI_EXPORT void mi_terminal_commit_text(MiTerminal* terminal, const char* utf8);
MI_EXPORT void mi_terminal_paste(MiTerminal* terminal, const char* utf8);
MI_EXPORT void mi_terminal_tap_modifier(MiTerminal* terminal, int modifier);
MI_EXPORT void mi_terminal_repeat_key(MiTerminal* terminal);
MI_EXPORT int mi_terminal_select_word(MiTerminal* terminal, int row, int column);
MI_EXPORT void mi_terminal_extend_selection(MiTerminal* terminal, int row, int column);
MI_EXPORT void mi_terminal_clear_selection(MiTerminal* terminal);
MI_EXPORT char* mi_terminal_selection_text(MiTerminal* terminal);
MI_EXPORT char* mi_terminal_link_at(MiTerminal* terminal, int row, int column);

#ifdef __cplusplus
}
#endif
