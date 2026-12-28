#pragma once

#include <stddef.h>

#ifdef __cplusplus
#include <cstring>
#include <string>
#include <string_view>
#endif

#define MI_EXPORT __attribute__((visibility("default")))

typedef struct MiText {
  const char* bytes;
  size_t size;
#ifdef __cplusplus
  MiText(const char* text) : bytes(text), size(text != nullptr ? std::strlen(text) : 0) {}
  MiText(const std::string& text) : bytes(text.data()), size(text.size()) {}
  MiText(std::string_view text) : bytes(text.data()), size(text.size()) {}
#endif
} MiText;

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*MiTransform)(void* context, const unsigned char* input, size_t input_size, unsigned char** output,
                           size_t* output_size);

MI_EXPORT char* mi_hosts_list(MiText hosts_path);
MI_EXPORT char* mi_hosts_put(MiText hosts_path, MiText host_json);
MI_EXPORT char* mi_hosts_remove(MiText hosts_path, MiText host_id);
MI_EXPORT char* mi_hosts_pin(MiText hosts_path, MiText host_id, MiText hop, MiText fingerprint);
MI_EXPORT char* mi_hosts_forget_key(MiText hosts_path, MiText host_id, MiText hop);

MI_EXPORT char* mi_keys_create(MiText keys_dir, MiText kind, MiText keystore_key, MiTransform wrap,
                               void* wrap_context);
MI_EXPORT char* mi_keys_rewrap(MiText keys_dir, MiText kind, MiTransform unwrap, void* unwrap_context,
                               MiText new_keystore_key, MiTransform wrap, void* wrap_context);
MI_EXPORT char* mi_keys_forget(MiText keys_dir, MiText kind);
MI_EXPORT char* mi_keys_list(MiText keys_dir);
MI_EXPORT char* mi_authorized_keys(MiText keys_dir, MiText device_name);
MI_EXPORT char* mi_jump_authorized_keys(MiText hosts_path, MiText keys_dir, MiText host_id,
                                        MiText device_name);

typedef struct MiCancel MiCancel;

MI_EXPORT MiCancel* mi_cancel_new(void);
MI_EXPORT void mi_cancel(MiCancel* cancel);
MI_EXPORT void mi_cancel_free(MiCancel* cancel);

MI_EXPORT char* mi_key_check(MiText hosts_path, MiText keys_dir, MiText host_id, MiText kind,
                             MiTransform unwrap, void* unwrap_context, MiCancel* cancel);

typedef struct MiLink MiLink;

MI_EXPORT char* mi_link_open(MiText hosts_path, MiText keys_dir, MiText host_id, MiTransform unwrap,
                             void* unwrap_context, MiLink** link);
MI_EXPORT void mi_link_connect(MiLink* link);
MI_EXPORT void mi_link_stop(MiLink* link);
MI_EXPORT void mi_link_close(MiLink* link);
MI_EXPORT int mi_link_wake_fd(MiLink* link);
MI_EXPORT char* mi_link_status(MiLink* link);
MI_EXPORT char* mi_link_terminals(MiLink* link, MiCancel* cancel);
MI_EXPORT char* mi_link_folders(MiLink* link, MiCancel* cancel);

typedef struct MiNotes MiNotes;

MI_EXPORT char* mi_notes_open(MiText files_dir, MiText device_name, MiNotes** notes);
MI_EXPORT char* mi_notes_link(MiNotes* notes, MiText hosts_path, MiText keys_dir,
                              MiTransform unwrap, void* unwrap_context);
MI_EXPORT void mi_notes_unlink(MiNotes* notes);
MI_EXPORT void mi_notes_close(MiNotes* notes);
MI_EXPORT int mi_notes_wake_fd(MiNotes* notes);
MI_EXPORT char* mi_notes_status(MiNotes* notes);
MI_EXPORT void mi_notes_sync(MiNotes* notes);
MI_EXPORT void mi_notes_sync_under(MiNotes* notes, int in_background, int on_wifi);
MI_EXPORT void mi_notes_keep_held_deletes(MiNotes* notes);
MI_EXPORT void mi_notes_approve_held_deletes(MiNotes* notes);
MI_EXPORT char* mi_notes_list(MiNotes* notes, MiText folder);
MI_EXPORT char* mi_notes_folders(MiNotes* notes);
MI_EXPORT char* mi_notes_find(MiNotes* notes, MiText query);
MI_EXPORT char* mi_notes_create(MiNotes* notes, MiText folder, MiText name);
MI_EXPORT char* mi_notes_create_folder(MiNotes* notes, MiText parent, MiText name);
MI_EXPORT char* mi_notes_rename(MiNotes* notes, MiText path, MiText new_name);
MI_EXPORT char* mi_notes_move(MiNotes* notes, MiText path, MiText destination);
MI_EXPORT char* mi_notes_delete(MiNotes* notes, MiText path);
MI_EXPORT char* mi_notes_deleted(MiNotes* notes);
MI_EXPORT char* mi_notes_restore(MiNotes* notes, MiText id);
MI_EXPORT char* mi_notes_read(MiNotes* notes, MiText path);
MI_EXPORT char* mi_notes_attach(MiNotes* notes, MiText note, MiText source, MiText name);
MI_EXPORT char* mi_notes_append(MiNotes* notes, MiText path, MiText text);
MI_EXPORT char* mi_notes_save(MiNotes* notes, MiText path, MiText base, MiText text);
MI_EXPORT int mi_notes_was_saved(MiNotes* notes, MiText path, MiText base, MiText text);
MI_EXPORT char* mi_notes_toggle_task(MiNotes* notes, MiText path, int line, MiText shown);
MI_EXPORT char* mi_reminder_choices(void);
MI_EXPORT char* mi_reminder_preview(MiText note, MiText when, long long now);
MI_EXPORT char* mi_notes_reminders(MiNotes* notes, long long now);
MI_EXPORT char* mi_notes_remind(MiNotes* notes, MiText path, MiText when, long long now);
MI_EXPORT char* mi_notes_remove_reminder(MiNotes* notes, MiText path, long long now);
MI_EXPORT char* mi_notes_snooze_reminder(MiNotes* notes, MiText path, long long now);
MI_EXPORT char* mi_notes_see_reminder(MiNotes* notes, MiText path, long long now);
MI_EXPORT char* mi_notes_ring_due(MiNotes* notes, long long now);

MI_EXPORT void mi_free(char* text);

typedef struct MiTerminal MiTerminal;

MI_EXPORT MiTerminal* mi_terminal_open_recording(MiText recording_path, MiText shell_path,
                                                 MiText after, int rows, int columns,
                                                 int prefetch_lines);
MI_EXPORT MiTerminal* mi_terminal_attach(MiLink* link, long long handle, int rows, int columns);
MI_EXPORT MiTerminal* mi_terminal_start(MiLink* link, MiText root, MiText command, int rows, int columns);
MI_EXPORT int mi_terminal_end(MiTerminal* terminal);
MI_EXPORT void mi_terminal_close(MiTerminal* terminal);
MI_EXPORT int mi_terminal_wake_fd(MiTerminal* terminal);
MI_EXPORT void mi_terminal_set_palette(MiTerminal* terminal, const unsigned int* argb, size_t count);
MI_EXPORT void mi_terminal_resize(MiTerminal* terminal, int rows, int columns);
MI_EXPORT void mi_terminal_repaint(MiTerminal* terminal);
MI_EXPORT void mi_terminal_scroll(MiTerminal* terminal, int rows_toward_older);
MI_EXPORT void mi_terminal_follow_output(MiTerminal* terminal);
MI_EXPORT int mi_terminal_frame(MiTerminal* terminal);
MI_EXPORT int* mi_terminal_ops(MiTerminal* terminal, size_t* count);
MI_EXPORT unsigned short* mi_terminal_text(MiTerminal* terminal, size_t* count);
MI_EXPORT int mi_terminal_key(MiTerminal* terminal, int keycode, int meta_state, int unicode, int base);
MI_EXPORT void mi_terminal_commit_text(MiTerminal* terminal, MiText utf8);
MI_EXPORT void mi_terminal_paste(MiTerminal* terminal, MiText utf8);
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
