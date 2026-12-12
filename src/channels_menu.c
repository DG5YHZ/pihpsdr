// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/* Channel list menu (FM repeater channels, CHIRP CSV).
 * The list is editable; the VFO encoder scrolls the list while the menu is open.
 */
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "channels.h"
#include "message.h"
#include "mode.h"
#include "new_menu.h"
#include "radio.h"

static GtkWidget *dialog = NULL;
static GtkWidget *tree = NULL;
static GtkListStore *store = NULL;
static GtkWidget *band_combo = NULL;
static GtkWidget *name_entry = NULL;
static GtkWidget *live_check = NULL;
static guint recall_timer = 0;

//
// ---------------------------------------------------------------
// filtering
// ---------------------------------------------------------------
//
static int band_pass(int sel, long long f) {
  switch (sel) {
  case 0: return 1;
  case 1: return f >= 28000000LL   && f <= 30000000LL;
  case 2: return f >= 144000000LL  && f <= 148000000LL;
  case 3: return f >= 430000000LL  && f <= 440000000LL;
  case 4: return f >= 1240000000LL && f <= 1300000000LL;
  default:
    return !(band_pass(1, f) || band_pass(2, f) || band_pass(3, f) || band_pass(4, f));
  }
}

static int name_pass(const char *filter, const char *name) {
  if (filter[0] == 0) { return 1; }
  size_t fl = strlen(filter), nl = strlen(name);
  if (fl > nl) { return 0; }
  for (size_t i = 0; i + fl <= nl; i++) {
    size_t k = 0;
    while (k < fl && tolower((unsigned char)name[i + k]) == tolower((unsigned char)filter[k])) { k++; }
    if (k == fl) { return 1; }
  }
  return 0;
}

static void populate(void) {
  if (store == NULL) { return; }
  chan_ensure_loaded();
  int sel = gtk_combo_box_get_active(GTK_COMBO_BOX(band_combo));
  const char *flt = gtk_entry_get_text(GTK_ENTRY(name_entry));
  gtk_list_store_clear(store);
  for (int i = 0; i < fmchan_count; i++) {
    if (band_pass(sel, fmchan[i].freq) && name_pass(flt, fmchan[i].name)) {
      GtkTreeIter it;
      gtk_list_store_append(store, &it);
      gtk_list_store_set(store, &it, 0, i, -1);
    }
  }
}

static void filter_changed_cb(GtkWidget *w, gpointer data) {
  populate();
}

//
// ---------------------------------------------------------------
// cell rendering / editing
// ---------------------------------------------------------------
//
static void cell_data_func(GtkTreeViewColumn *col, GtkCellRenderer *cell, GtkTreeModel *model,
                           GtkTreeIter *iter, gpointer data) {
  int column = GPOINTER_TO_INT(data);
  int idx;
  char text[64];
  gtk_tree_model_get(model, iter, 0, &idx, -1);
  if (idx < 0 || idx >= fmchan_count) {
    g_object_set(cell, "text", "", NULL);
    return;
  }
  const FMCHAN *c = &fmchan[idx];
  text[0] = 0;
  switch (column) {
  case 1: snprintf(text, sizeof(text), "%s", c->name); break;
  case 2: snprintf(text, sizeof(text), "%.4f", (double) c->freq * 1E-6); break;
  case 3:
    snprintf(text, sizeof(text), "%s", c->duplex == CHAN_DUP_PLUS ? "+" :
             c->duplex == CHAN_DUP_MINUS ? "-" : c->duplex == CHAN_DUP_SPLIT ? "split" : "");
    break;
  case 4:
    if (c->duplex != CHAN_DUP_SIMPLEX) { snprintf(text, sizeof(text), "%.4f", (double) c->offset * 1E-6); }
    break;
  case 5:
    if (c->tone_mode == CHAN_TONE_TONE) { snprintf(text, sizeof(text), "%.1f", c->rtone); }
    if (c->tone_mode == CHAN_TONE_TSQL) { snprintf(text, sizeof(text), "T%.1f", c->ctone); }
    break;
  case 6: snprintf(text, sizeof(text), "%s", chan_mode_string(c->mode)); break;
  default: break;
  }
  g_object_set(cell, "text", text, NULL);
}

static void cell_edited_cb(GtkCellRendererText *cell, gchar *path_str, gchar *new_text, gpointer data) {
  int column = GPOINTER_TO_INT(data);
  GtkTreeIter it;
  int idx;
  if (!gtk_tree_model_get_iter_from_string(GTK_TREE_MODEL(store), &it, path_str)) { return; }
  gtk_tree_model_get(GTK_TREE_MODEL(store), &it, 0, &idx, -1);
  if (idx < 0 || idx >= fmchan_count) { return; }
  FMCHAN *c = &fmchan[idx];
  double v;
  switch (column) {
  case 1:
    snprintf(c->name, sizeof(c->name), "%s", new_text);
    for (char *p = c->name; *p; p++) { if (*p == ',' || *p == '"') { *p = ' '; } }
    break;
  case 2:
    v = atof(new_text);
    if (v > 0.0) { c->freq = (long long) (v * 1E6 + 0.5); }
    break;
  case 3:
    if (new_text[0] == '+') { c->duplex = CHAN_DUP_PLUS; }
    else if (new_text[0] == '-') { c->duplex = CHAN_DUP_MINUS; }
    else if (new_text[0] == 's' || new_text[0] == 'S') { c->duplex = CHAN_DUP_SPLIT; }
    else { c->duplex = CHAN_DUP_SIMPLEX; }
    break;
  case 4:
    v = atof(new_text);
    if (v >= 0.0) { c->offset = (long long) (v * 1E6 + 0.5); }
    break;
  case 5:
    if (new_text[0] == 0) {
      c->tone_mode = CHAN_TONE_NONE;
    } else if (new_text[0] == 'T' || new_text[0] == 't') {
      v = atof(new_text + 1);
      if (v > 0.0) { c->tone_mode = CHAN_TONE_TSQL; c->ctone = v; }
    } else {
      v = atof(new_text);
      if (v > 0.0) { c->tone_mode = CHAN_TONE_TONE; c->rtone = v; }
    }
    break;
  case 6:
    if (!strcasecmp(new_text, "FM")) { c->mode = CHAN_FM; }
    else if (!strcasecmp(new_text, "AM")) { c->mode = CHAN_AM; }
    else { c->mode = CHAN_NFM; }
    break;
  default:
    break;
  }
  chan_save();
  GtkTreePath *p = gtk_tree_path_new_from_string(path_str);
  gtk_tree_model_row_changed(GTK_TREE_MODEL(store), p, &it);
  gtk_tree_path_free(p);
}

//
// ---------------------------------------------------------------
// selection helpers
// ---------------------------------------------------------------
//
static int selected_index(void) {
  GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
  GtkTreeModel *model;
  GtkTreeIter it;
  int idx = -1;
  if (gtk_tree_selection_get_selected(sel, &model, &it)) {
    gtk_tree_model_get(model, &it, 0, &idx, -1);
  }
  return idx;
}

static void recall_selected(void) {
  int idx = selected_index();
  if (idx >= 0) { chan_recall(idx); }
}

static void row_activated_cb(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
  GtkTreeIter it;
  int idx;
  if (gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &it, path)) {
    gtk_tree_model_get(GTK_TREE_MODEL(store), &it, 0, &idx, -1);
    chan_recall(idx);
  }
}

//
// ---------------------------------------------------------------
// encoder scrolling
// ---------------------------------------------------------------
//
static gboolean recall_timeout_cb(gpointer data) {
  recall_timer = 0;
  if (dialog != NULL) { recall_selected(); }
  return FALSE;
}

static gboolean scroll_idle_cb(gpointer data) {
  int steps = GPOINTER_TO_INT(data);
  if (dialog == NULL || tree == NULL) { return FALSE; }
  GtkTreeModel *model = GTK_TREE_MODEL(store);
  int n = gtk_tree_model_iter_n_children(model, NULL);
  if (n == 0) { return FALSE; }
  int cur = -1;
  GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
  GtkTreeIter it;
  if (gtk_tree_selection_get_selected(sel, NULL, &it)) {
    GtkTreePath *p = gtk_tree_model_get_path(model, &it);
    cur = gtk_tree_path_get_indices(p)[0];
    gtk_tree_path_free(p);
  }
  int next = (cur < 0) ? (steps > 0 ? 0 : n - 1) : cur + steps;
  if (next < 0) { next = 0; }
  if (next >= n) { next = n - 1; }
  GtkTreePath *np = gtk_tree_path_new_from_indices(next, -1);
  gtk_tree_view_set_cursor(GTK_TREE_VIEW(tree), np, NULL, FALSE);
  gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(tree), np, NULL, TRUE, 0.5, 0.0);
  gtk_tree_path_free(np);
  if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(live_check))) {
    if (recall_timer) { g_source_remove(recall_timer); }
    recall_timer = g_timeout_add(500, recall_timeout_cb, NULL);
  }
  return FALSE;
}

int channels_menu_is_open(void) {
  return dialog != NULL;
}

void channels_menu_scroll(int steps) {
  if (dialog == NULL || steps == 0) { return; }
  g_idle_add(scroll_idle_cb, GINT_TO_POINTER(steps));
}

//
// ---------------------------------------------------------------
// buttons
// ---------------------------------------------------------------
//
static void cleanup(void) {
  if (dialog != NULL) {
    GtkWidget *tmp = dialog;
    dialog = NULL;
    tree = NULL;
    store = NULL;
    if (recall_timer) { g_source_remove(recall_timer); recall_timer = 0; }
    gtk_widget_destroy(tmp);
    sub_menu = NULL;
    active_menu = NO_MENU;
  }
}

static gboolean close_cb(void) {
  cleanup();
  return TRUE;
}

static void recall_btn_cb(GtkWidget *w, gpointer data) {
  recall_selected();
}

static void new_btn_cb(GtkWidget *w, gpointer data) {
  int idx = chan_add_current();
  if (idx >= 0) {
    populate();
    GtkTreeModel *model = GTK_TREE_MODEL(store);
    int n = gtk_tree_model_iter_n_children(model, NULL);
    for (int r = 0; r < n; r++) {
      GtkTreeIter it;
      int i2;
      if (gtk_tree_model_iter_nth_child(model, &it, NULL, r)) {
        gtk_tree_model_get(model, &it, 0, &i2, -1);
        if (i2 == idx) {
          GtkTreePath *p = gtk_tree_path_new_from_indices(r, -1);
          gtk_tree_view_set_cursor(GTK_TREE_VIEW(tree), p, NULL, FALSE);
          gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(tree), p, NULL, TRUE, 0.5, 0.0);
          gtk_tree_path_free(p);
          break;
        }
      }
    }
  }
}

static void delete_btn_cb(GtkWidget *w, gpointer data) {
  int idx = selected_index();
  if (idx >= 0) {
    chan_delete(idx);
    populate();
  }
}

static void reload_abl_cb(GtkWidget *w, gpointer data) {
  chan_reload_ablagen();
}

static void import_export_cb(GtkWidget *w, gpointer data) {
  int what = GPOINTER_TO_INT(data);      // 0 = import/replace, 1 = import/append, 2 = export
  GtkWidget *fc = gtk_file_chooser_dialog_new(
                    what == 2 ? "Export channels (CHIRP CSV)" : "Import channels (CHIRP CSV)",
                    GTK_WINDOW(dialog),
                    what == 2 ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
                    "Cancel", GTK_RESPONSE_CANCEL,
                    what == 2 ? "Save" : "Open", GTK_RESPONSE_ACCEPT, NULL);
  if (what == 2) {
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), "kanaele_export.csv");
  }
  GtkFileFilter *ff = gtk_file_filter_new();
  gtk_file_filter_set_name(ff, "CSV");
  gtk_file_filter_add_pattern(ff, "*.csv");
  gtk_file_filter_add_pattern(ff, "*.CSV");
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), ff);
  if (gtk_dialog_run(GTK_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
    char *fn = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
    if (fn != NULL) {
      int rc;
      if (what == 2) {
        rc = chan_export(fn);
        t_print("%s: export to %s rc=%d\n", __func__, fn, rc);
      } else {
        rc = chan_import(fn, what == 1);
        t_print("%s: import from %s: %d channels\n", __func__, fn, rc);
        populate();
      }
      g_free(fn);
    }
  }
  gtk_widget_destroy(fc);
}

static GtkWidget *add_button(GtkWidget *box, const char *label, GCallback cb, gpointer data) {
  GtkWidget *b = gtk_button_new_with_label(label);
  g_signal_connect(b, "clicked", cb, data);
  gtk_box_pack_start(GTK_BOX(box), b, TRUE, TRUE, 0);
  return b;
}

static void add_column(const char *title, int col, int editable, int minw) {
  GtkCellRenderer *r = gtk_cell_renderer_text_new();
  GtkTreeViewColumn *tc = gtk_tree_view_column_new_with_attributes(title, r, NULL);
  gtk_tree_view_column_set_cell_data_func(tc, r, cell_data_func, GINT_TO_POINTER(col), NULL);
  gtk_tree_view_column_set_min_width(tc, minw);
  if (editable) {
    g_object_set(r, "editable", TRUE, NULL);
    g_signal_connect(r, "edited", G_CALLBACK(cell_edited_cb), GINT_TO_POINTER(col));
  }
  gtk_tree_view_append_column(GTK_TREE_VIEW(tree), tc);
}

//
// ---------------------------------------------------------------
// the menu
// ---------------------------------------------------------------
//
static void chan_mode_cb(GtkWidget *w, gpointer data) {
  chan_mode_set(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w)));
}

void channels_menu(GtkWidget *parent) {
  chan_ensure_loaded();
  dialog = gtk_dialog_new();
  gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(parent));
  GtkWidget *headerbar = gtk_header_bar_new();
  gtk_window_set_titlebar(GTK_WINDOW(dialog), headerbar);
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(headerbar), TRUE);
  gtk_header_bar_set_title(GTK_HEADER_BAR(headerbar), "piHPSDR - Channels");
  g_signal_connect(dialog, "delete_event", G_CALLBACK(close_cb), NULL);
  g_signal_connect(dialog, "destroy", G_CALLBACK(close_cb), NULL);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
  GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
  gtk_container_add(GTK_CONTAINER(content), vbox);
  //
  // button row
  //
  GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  GtkWidget *cb = add_button(hb, "Close", G_CALLBACK(close_cb), NULL);
  gtk_widget_set_name(cb, "close_button");
  add_button(hb, "Recall", G_CALLBACK(recall_btn_cb), NULL);
  add_button(hb, "New", G_CALLBACK(new_btn_cb), NULL);
  add_button(hb, "Delete", G_CALLBACK(delete_btn_cb), NULL);
  add_button(hb, "Import", G_CALLBACK(import_export_cb), GINT_TO_POINTER(0));
  add_button(hb, "Append", G_CALLBACK(import_export_cb), GINT_TO_POINTER(1));
  add_button(hb, "Export", G_CALLBACK(import_export_cb), GINT_TO_POINTER(2));
  add_button(hb, "Reload offsets", G_CALLBACK(reload_abl_cb), NULL);
  gtk_box_pack_start(GTK_BOX(vbox), hb, FALSE, FALSE, 0);
  //
  // filter row
  //
  GtkWidget *fb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  band_combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "All");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "10m");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "2m");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "70cm");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "23cm");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(band_combo), "Other");
  gtk_combo_box_set_active(GTK_COMBO_BOX(band_combo), 0);
  g_signal_connect(band_combo, "changed", G_CALLBACK(filter_changed_cb), NULL);
  gtk_box_pack_start(GTK_BOX(fb), band_combo, FALSE, FALSE, 0);
  name_entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(name_entry), "name filter");
  g_signal_connect(name_entry, "changed", G_CALLBACK(filter_changed_cb), NULL);
  gtk_box_pack_start(GTK_BOX(fb), name_entry, TRUE, TRUE, 0);
  live_check = gtk_check_button_new_with_label("Recall when scrolling (VFO encoder)");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(live_check), TRUE);
  gtk_box_pack_start(GTK_BOX(fb), live_check, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(vbox), fb, FALSE, FALSE, 0);
  //
  // channel mode
  //
  GtkWidget *mode_check = gtk_check_button_new_with_label("Channel mode (VFO encoder jumps from channel to channel, no free tuning)");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mode_check), chan_mode);
  g_signal_connect(mode_check, "toggled", G_CALLBACK(chan_mode_cb), NULL);
  gtk_box_pack_start(GTK_BOX(vbox), mode_check, FALSE, FALSE, 0);
  //
  // list
  //
  store = gtk_list_store_new(1, G_TYPE_INT);
  tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
  g_object_unref(store);
  gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(tree), FALSE);
  add_column("Name",    1, 1, 140);
  add_column("RX MHz",  2, 1, 110);
  add_column("Dup",     3, 1, 50);
  add_column("Offset",  4, 1, 90);
  add_column("Tone",    5, 1, 70);
  add_column("Mode",    6, 1, 70);
  g_signal_connect(tree, "row-activated", G_CALLBACK(row_activated_cb), NULL);
  GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_ALWAYS);
  gtk_scrolled_window_set_kinetic_scrolling(GTK_SCROLLED_WINDOW(sw), TRUE);
  gtk_widget_set_size_request(sw, 640, 250);
  gtk_container_add(GTK_CONTAINER(sw), tree);
  gtk_box_pack_start(GTK_BOX(vbox), sw, TRUE, TRUE, 0);
  populate();
  sub_menu = dialog;
  gtk_widget_show_all(dialog);
}
