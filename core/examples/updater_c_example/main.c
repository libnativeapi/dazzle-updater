// Configures the updater through the C ABI and runs one check.
//
// Usage: updater_c_example <release-index-url> [public-key] [current-version] [channel] [distribution] [accept-language]
#include <dazzle_updater.h>
#include <stdio.h>

static void PrintError(const char* action) {
  char* code = dazzle_updater_get_error_code();
  char* message = dazzle_updater_get_error_message();
  fprintf(stderr, "%s failed: %s: %s\n", action, code ? code : "", message ? message : "");
  dazzle_free_c_str(code);
  dazzle_free_c_str(message);
}

int main(int argc, char** argv) {
  if (argc < 2) {
    /* `make examples` runs this program without arguments, which prints the usage and
       succeeds; a real run needs a release index to check. */
    fprintf(stderr,
            "usage: updater_c_example <release-index-url> [public-key] [current-version] "
            "[channel] [distribution] [accept-language]\n");
    return 0;
  }
  dazzle_release_index_source_set_url(argv[1]);

  if (argc > 2 && argv[2][0] != '\0') {
    dazzle_updater_set_public_key(argv[2]);
  }
  if (argc > 3 && argv[3][0] != '\0') {
    dazzle_updater_set_current_version(argv[3]);
  }
  if (argc > 4 && argv[4][0] != '\0') {
    dazzle_updater_set_channel(argv[4]);
  }
  if (argc > 5 && argv[5][0] != '\0') {
    dazzle_updater_set_distribution(argv[5]);
  }
  if (argc > 6 && argv[6][0] != '\0') {
    dazzle_release_index_source_set_accept_language(argv[6]);
  }

  char* source = dazzle_updater_get_source();
  char* channel = dazzle_updater_get_channel();
  char* distribution = dazzle_updater_get_distribution();
  char* version = dazzle_updater_get_current_version();
  printf("source:          %s\n", source ? source : "");
  printf("channel:         %s\n", channel ? channel : "");
  printf("distribution:    %s\n", distribution ? distribution : "");
  printf("current version: %s\n", version ? version : "");
  dazzle_free_c_str(source);
  dazzle_free_c_str(channel);
  dazzle_free_c_str(distribution);
  dazzle_free_c_str(version);

  if (!dazzle_updater_check_for_updates()) {
    PrintError("check");
    return 1;
  }
  if (!dazzle_updater_is_update_available()) {
    printf("up to date\n");
    return 0;
  }

  char* update = dazzle_updater_get_update_display_version();
  char* action = dazzle_updater_get_update_action();
  char* store_url = dazzle_updater_get_update_store_url();
  printf("update:          %s (action=%s)\n", update ? update : "", action ? action : "");
  if (store_url) {
    printf("store url:       %s\n", store_url);
  }
  dazzle_free_c_str(update);
  dazzle_free_c_str(action);
  dazzle_free_c_str(store_url);
  return 0;
}
