/* runtime_device_info_windows.c - Windows' facts about the PC for lib/DeviceInfo, included by
 * rae_runtime.c.
 *
 * Platform reason: the registry, which holds the model and the build, GlobalMemoryStatusEx for the
 * memory and GetUserDefaultLocaleName for the locale. One call each. */

/* A text value of a key under HKEY_LOCAL_MACHINE, "" when there is none */
rae_String rae_ext_DeviceInfo_registryText(rae_String key, rae_String name) {
  char value[512] = "";
  DWORD size = sizeof(value);
  if (!key.data || !name.data ||
      RegGetValueA(HKEY_LOCAL_MACHINE, (const char*)key.data, (const char*)name.data, RRF_RT_REG_SZ, NULL, value,
                   &size) != ERROR_SUCCESS)
    return rae_ext_rae_str_from_cstr("");
  return rae_ext_rae_str_from_cstr(value);
}

/* The physical memory in bytes, -1 when not known */
int64_t rae_ext_DeviceInfo_memoryBytes(void) {
  MEMORYSTATUSEX status = {.dwLength = sizeof(MEMORYSTATUSEX)};
  return GlobalMemoryStatusEx(&status) ? (int64_t)status.ullTotalPhys : -1;
}

/* The person's locale as a language tag ("en-FI"), "" when there is none */
rae_String rae_ext_DeviceInfo_userLocale(void) {
  wchar_t wide[LOCALE_NAME_MAX_LENGTH] = L"";
  char text[LOCALE_NAME_MAX_LENGTH * 3] = "";
  GetUserDefaultLocaleName(wide, LOCALE_NAME_MAX_LENGTH);
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, sizeof(text), NULL, NULL);
  return rae_ext_rae_str_from_cstr(text);
}
