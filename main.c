#include <gtk/gtk.h>

typedef struct {
    GtkWidget *form;
    GtkWidget *path_entry;
    GtkWidget *message_entry;
    GtkTextBuffer *output;
    GtkWidget *commit_button;
    GtkWidget *progress_bar;
    GtkWidget *status_label;
} AppWidgets;

typedef struct {
    GtkWidget *form;
    GtkTextBuffer *output;
    char *path;
    char *message;
    unsigned int step;
    GtkWidget *progress_bar;
    GtkWidget *status_label;
} CommitJob;

static void append_output(GtkTextBuffer *buffer, const char *text)
{
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert(buffer, &end, text, -1);
}

static void update_progress(GtkWidget *progress_bar, guint step, guint total)
{
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress_bar), (double)(step + 1) / total);
}

static void finish_job(CommitJob *job)
{
    gtk_widget_set_sensitive(job->form, TRUE);
    gtk_widget_set_visible(job->progress_bar, FALSE);
    g_object_unref(job->form);
    g_object_unref(job->output);
    g_free(job->path);
    g_free(job->message);
    g_free(job);
}

static void run_next_command(CommitJob *job);

static void append_command_output(GtkTextBuffer *buffer, GBytes *output)
{
    if (output != NULL) {
        gsize length;
        const char *bytes = g_bytes_get_data(output, &length);
        if (length > 0) {
            char *text = g_utf8_make_valid(bytes, length);
            append_output(buffer, text);
            g_free(text);
        }
        g_bytes_unref(output);
    }
}

static void command_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    CommitJob *job = data;
    GSubprocess *process = G_SUBPROCESS(source);
    GBytes *output = NULL;
    GBytes *error_output = NULL;
    GError *error = NULL;

    if (!g_subprocess_communicate_finish(process, result, &output, &error_output, &error)) {
        char *message = g_strdup_printf("Command execution failed: %s\n", error->message);
        append_output(job->output, message);
        gtk_label_set_text(GTK_LABEL(job->status_label), "❌ Error");
        g_free(message);
        g_clear_error(&error);
        finish_job(job);
        return;
    }

    append_command_output(job->output, output);
    append_command_output(job->output, error_output);

    if (!g_subprocess_get_successful(process)) {
        char *message;
        if (g_subprocess_get_if_exited(process)) {
            message = g_strdup_printf("\nCommand execution failed (Exit code: %d).\n", g_subprocess_get_exit_status(process));
        } else {
            message = g_strdup("\nThe command terminated abnormally. Subsequent processing has been aborted.\n");
        }
        append_output(job->output, message);
        gtk_label_set_text(GTK_LABEL(job->status_label), "❌ Failed");
        g_free(message);
        if (job->step == 3) {
            append_output(job->output,
                          "The commit has already been created. Please check your settings and authentication, then try running `git push` again.\n");
        }
        finish_job(job);
        return;
    }

    update_progress(job->progress_bar, job->step, 4);
    job->step++;
    run_next_command(job);
}

static void run_next_command(CommitJob *job)
{
    static const char *labels[] = { "git status", "git add .", "git commit", "git push" };
    static const char *emojis[] = { "📋", "✅", "💾", "🚀" };
    const char *argv[8] = { "git", "-C", job->path, NULL, NULL, NULL, NULL, NULL };
    GSubprocessLauncher *launcher;
    GSubprocess *process;
    GError *error = NULL;

    if (job->step == G_N_ELEMENTS(labels)) {
        append_output(job->output, "\n✨ All commands have been completed successfully!\n");
        gtk_label_set_text(GTK_LABEL(job->status_label), "✅ Completed");
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(job->progress_bar), 1.0);
        finish_job(job);
        return;
    }

    switch (job->step) {
    case 0:
        argv[3] = "status";
        break;
    case 1:
        argv[3] = "add";
        argv[4] = ".";
        break;
    case 2:
        argv[3] = "commit";
        argv[4] = "-m";
        argv[5] = job->message;
        break;
    case 3:
        argv[3] = "push";
        break;
    }

    char *status_text = g_strdup_printf("%s %s", emojis[job->step], labels[job->step]);
    gtk_label_set_text(GTK_LABEL(job->status_label), status_text);
    char *heading = g_strdup_printf("\n%s > %s\n", emojis[job->step], labels[job->step]);
    append_output(job->output, heading);
    g_free(heading);
    g_free(status_text);

    launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                         G_SUBPROCESS_FLAGS_STDERR_PIPE);
    g_subprocess_launcher_setenv(launcher, "GIT_TERMINAL_PROMPT", "0", TRUE);
    process = g_subprocess_launcher_spawnv(launcher, argv, &error);
    g_object_unref(launcher);
    if (process == NULL) {
        char *message = g_strdup_printf("Cannot launch Git: %s\n", error->message);
        append_output(job->output, message);
        gtk_label_set_text(GTK_LABEL(job->status_label), "❌ Error");
        g_free(message);
        g_clear_error(&error);
        finish_job(job);
        return;
    }

    g_subprocess_communicate_async(process, NULL, NULL, command_finished, job);
    g_object_unref(process);
}

static void commit_clicked(GtkButton *button, gpointer data)
{
    AppWidgets *widgets = data;
    const char *path = gtk_editable_get_text(GTK_EDITABLE(widgets->path_entry));
    const char *message = gtk_editable_get_text(GTK_EDITABLE(widgets->message_entry));
    char *trimmed_message = g_strdup(message);
    CommitJob *job;

    (void)button;
    gtk_text_buffer_set_text(widgets->output, "", -1);
    gtk_label_set_text(GTK_LABEL(widgets->status_label), "⏳ Validating...");
    
    if (!g_file_test(path, G_FILE_TEST_IS_DIR)) {
        append_output(widgets->output, "❌ Please specify an existing folder.\n");
        gtk_label_set_text(GTK_LABEL(widgets->status_label), "❌ Invalid path");
        g_free(trimmed_message);
        return;
    }
    if (*g_strstrip(trimmed_message) == '\0') {
        append_output(widgets->output, "❌ Please enter a commit message.\n");
        gtk_label_set_text(GTK_LABEL(widgets->status_label), "❌ No message");
        g_free(trimmed_message);
        return;
    }
    g_free(trimmed_message);

    job = g_new0(CommitJob, 1);
    job->form = g_object_ref(widgets->form);
    job->output = g_object_ref(widgets->output);
    job->path = g_strdup(path);
    job->message = g_strdup(message);
    job->progress_bar = widgets->progress_bar;
    job->status_label = widgets->status_label;
    gtk_widget_set_sensitive(job->form, FALSE);
    gtk_widget_set_visible(job->progress_bar, TRUE);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(job->progress_bar), 0.0);
    gtk_label_set_text(GTK_LABEL(widgets->status_label), "🚀 Starting...");
    run_next_command(job);
}

static void folder_selected(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkEditable *entry = GTK_EDITABLE(data);
    GError *error = NULL;
    GFile *folder = gtk_file_dialog_select_folder_finish(
        GTK_FILE_DIALOG(source), result, &error
    );

    if (folder != NULL) {
        char *path = g_file_get_path(folder);
        if (path != NULL) {
            gtk_editable_set_text(entry, path);
            g_free(path);
        } else {
            g_warning("Selected folder does not have a local path");
        }
        g_object_unref(folder);
    } else if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)
               && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED)) {
        g_warning("Folder selection failed: %s", error ? error->message : "unknown error");
    }
    g_clear_error(&error);
    g_object_unref(entry);
}

static void select_folder(GtkButton *button, gpointer data)
{
    GtkWindow *window = GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button)));
    GtkFileDialog *dialog = gtk_file_dialog_new();

    gtk_file_dialog_set_title(dialog, "Select folder");
    gtk_file_dialog_set_accept_label(dialog, "Select");
    gtk_file_dialog_select_folder(dialog, window, NULL, folder_selected, g_object_ref(data));
    g_object_unref(dialog);
}

static void activate(GtkApplication *app, gpointer data)
{
    GtkWidget *window;
    GtkWidget *main_box;
    GtkWidget *header_box;
    GtkWidget *header_label;
    GtkWidget *form_card;
    GtkWidget *form;
    GtkWidget *path_row;
    GtkWidget *commit_row;
    GtkWidget *progress_box;
    GtkWidget *status_label;
    GtkWidget *progress_bar;
    GtkWidget *entry;
    GtkWidget *button;
    GtkWidget *scroll;
    GtkWidget *output;
    GtkCssProvider *provider;
    AppWidgets *widgets = g_new0(AppWidgets, 1);

    (void)data;

    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "AutoCommitter");
    gtk_window_set_default_size(GTK_WINDOW(window), 700, 600);

    provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider,
        "window { background-color: #f5f5f7; }"
        ".card { background-color: white; border-radius: 12px; padding: 20px; box-shadow: 0 2px 8px rgba(0,0,0,0.1); }"
        ".header { font-size: 32px; font-weight: bold; color: #1d1d1f; margin-bottom: 8px; }"
        ".subheader { font-size: 16px; color: #86868b; margin-bottom: 20px; }"
        ".status-label { font-size: 14px; font-weight: 500; color: #1d1d1f; }"
        "entry { border-radius: 8px; padding: 10px 12px; border: 1px solid #d5d5d7; background-color: #f5f5f7; }"
        "button { border-radius: 8px; padding: 10px 24px; background-color: #0071e3; color: white; font-weight: 500; border: none; cursor: pointer; }"
        "button:hover { background-color: #0077ed; }"
        "button:active { background-color: #0066e6; }"
        "progressbar { min-height: 6px; border-radius: 3px; background-color: #e5e5ea; }"
        "textview { background-color: #f9f9fb; color: #1d1d1f; font-family: monospace; font-size: 11px; padding: 12px; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                                              GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
    gtk_widget_set_margin_top(main_box, 24);
    gtk_widget_set_margin_bottom(main_box, 24);
    gtk_widget_set_margin_start(main_box, 24);
    gtk_widget_set_margin_end(main_box, 24);

    header_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    header_label = gtk_label_new("🔄 AutoCommitter");
    gtk_widget_add_css_class(header_label, "header");
    gtk_box_append(GTK_BOX(header_box), header_label);
    
    GtkWidget *subheader = gtk_label_new("Automate your Git workflow with ease");
    gtk_widget_add_css_class(subheader, "subheader");
    gtk_label_set_xalign(GTK_LABEL(subheader), 0);
    gtk_box_append(GTK_BOX(header_box), subheader);
    gtk_box_append(GTK_BOX(main_box), header_box);

    form_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(form_card, "card");
    
    form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    widgets->form = form;

    path_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(form), path_row);

    entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "📁 Folder path");
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_box_append(GTK_BOX(path_row), entry);
    widgets->path_entry = entry;

    button = gtk_button_new_with_label("Select folder");
    g_signal_connect(button, "clicked", G_CALLBACK(select_folder), entry);
    gtk_box_append(GTK_BOX(path_row), button);

    commit_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(form), commit_row);

    entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "💬 Commit message");
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_box_append(GTK_BOX(commit_row), entry);
    widgets->message_entry = entry;

    button = gtk_button_new_with_label("Commit");
    widgets->commit_button = button;
    g_signal_connect(button, "clicked", G_CALLBACK(commit_clicked), widgets);
    gtk_box_append(GTK_BOX(commit_row), button);

    gtk_box_append(GTK_BOX(form_card), form);

    progress_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_visible(progress_box, FALSE);
    
    status_label = gtk_label_new("Status");
    gtk_widget_add_css_class(status_label, "status-label");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0);
    gtk_box_append(GTK_BOX(progress_box), status_label);
    widgets->status_label = status_label;

    progress_bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progress_bar), FALSE);
    gtk_box_append(GTK_BOX(progress_box), progress_bar);
    widgets->progress_bar = progress_bar;
    gtk_widget_set_visible(progress_bar, FALSE);

    gtk_box_append(GTK_BOX(form_card), progress_box);
    gtk_box_append(GTK_BOX(main_box), form_card);

    output = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(output), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(output), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(output), GTK_WRAP_WORD_CHAR);
    widgets->output = gtk_text_view_get_buffer(GTK_TEXT_VIEW(output));
    scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), output);
    gtk_widget_add_css_class(scroll, "card");
    gtk_box_append(GTK_BOX(main_box), scroll);

    gtk_window_set_child(GTK_WINDOW(window), main_box);
    g_object_set_data_full(G_OBJECT(window), "app-widgets", widgets, g_free);
    gtk_window_present(GTK_WINDOW(window));
}

int main(int argc, char **argv)
{
    GtkApplication *app;

    app = gtk_application_new(
        "org.example.application",
        G_APPLICATION_DEFAULT_FLAGS
    );

    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);

    return status;
}