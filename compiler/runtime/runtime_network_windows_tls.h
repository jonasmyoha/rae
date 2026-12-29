/* TLS for runtime_network_windows.c, which includes this: Schannel, Windows' own TLS, checked
 * against the system's certificate store.
 *
 * Platform reason: Schannel and the store are reached only through the SSPI and crypt32 C APIs.
 * Both libraries are opened when the first TLS connection is made, so a program that makes none
 * neither links nor loads them.
 *
 * Nothing here waits or touches the socket: bytes from the server are in `c->in`, bytes for it go
 * to `c->out`, and what they carry comes out in `c->plain`. */
#ifndef RAE_RUNTIME_NETWORK_WINDOWS_TLS_H
#define RAE_RUNTIME_NETWORK_WINDOWS_TLS_H

#define RAE_NW_TLS_FLAGS (ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | \
                          ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_USE_SUPPLIED_CREDS)

static PSecurityFunctionTableW g_rae_nw_sspi = NULL;

/* What the trust anchor's check calls in crypt32 */
static struct {
  PCCERT_CONTEXT (WINAPI *createCertificate)(DWORD, const BYTE*, DWORD);
  BOOL (WINAPI *freeCertificate)(PCCERT_CONTEXT);
  HCERTSTORE (WINAPI *openStore)(LPCSTR, DWORD, HCRYPTPROV_LEGACY, DWORD, const void*);
  BOOL (WINAPI *closeStore)(HCERTSTORE, DWORD);
  BOOL (WINAPI *addToStore)(HCERTSTORE, PCCERT_CONTEXT, DWORD, PCCERT_CONTEXT*);
  BOOL (WINAPI *createEngine)(PCERT_CHAIN_ENGINE_CONFIG, HCERTCHAINENGINE*);
  VOID (WINAPI *freeEngine)(HCERTCHAINENGINE);
  BOOL (WINAPI *getChain)(HCERTCHAINENGINE, PCCERT_CONTEXT, LPFILETIME, HCERTSTORE, PCERT_CHAIN_PARA, DWORD,
                          LPVOID, PCCERT_CHAIN_CONTEXT*);
  VOID (WINAPI *freeChain)(PCCERT_CHAIN_CONTEXT);
  BOOL (WINAPI *verifyPolicy)(LPCSTR, PCCERT_CHAIN_CONTEXT, PCERT_CHAIN_POLICY_PARA, PCERT_CHAIN_POLICY_STATUS);
  int ready;
} g_rae_nw_crypt;

static void rae_nw_tls_load(void) {
  HMODULE security = LoadLibraryExW(L"secur32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (security) {
    INIT_SECURITY_INTERFACE_W table =
        (INIT_SECURITY_INTERFACE_W)(void*)GetProcAddress(security, "InitSecurityInterfaceW");
    if (table) g_rae_nw_sspi = table();
  }
  HMODULE crypt = LoadLibraryExW(L"crypt32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!crypt) return;
  int found = 1;
#define RAE_NW_CRYPT(field, name) \
  found &= (*(void**)&g_rae_nw_crypt.field = (void*)GetProcAddress(crypt, name)) != NULL
  RAE_NW_CRYPT(createCertificate, "CertCreateCertificateContext");
  RAE_NW_CRYPT(freeCertificate, "CertFreeCertificateContext");
  RAE_NW_CRYPT(openStore, "CertOpenStore");
  RAE_NW_CRYPT(closeStore, "CertCloseStore");
  RAE_NW_CRYPT(addToStore, "CertAddCertificateContextToStore");
  RAE_NW_CRYPT(createEngine, "CertCreateCertificateChainEngine");
  RAE_NW_CRYPT(freeEngine, "CertFreeCertificateChainEngine");
  RAE_NW_CRYPT(getChain, "CertGetCertificateChain");
  RAE_NW_CRYPT(freeChain, "CertFreeCertificateChain");
  RAE_NW_CRYPT(verifyPolicy, "CertVerifyCertificateChainPolicy");
#undef RAE_NW_CRYPT
  g_rae_nw_crypt.ready = found;
}

static int rae_nw_tls_available(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, rae_nw_tls_load);
  return g_rae_nw_sspi != NULL;
}

/* Whether these bytes are a certificate (DER) */
static int rae_nw_is_certificate(const uint8_t* der, int64_t count) {
  if (!rae_nw_tls_available() || !g_rae_nw_crypt.ready) return 0;
  PCCERT_CONTEXT certificate = g_rae_nw_crypt.createCertificate(X509_ASN_ENCODING, der, (DWORD)count);
  if (!certificate) return 0;
  g_rae_nw_crypt.freeCertificate(certificate);
  return 1;
}

static void rae_nw_tls_end(RaeNwConnection* c) {
  if (c->haveContext) g_rae_nw_sspi->DeleteSecurityContext(&c->context);
  if (c->haveCredentials) g_rae_nw_sspi->FreeCredentialsHandle(&c->credentials);
  c->haveContext = 0;
  c->haveCredentials = 0;
  c->handshaking = 0;
}

/* The client's credentials: which TLS versions (the system's choice) and who checks the server's
 * certificate: Schannel itself, or nobody yet (`insecure`, and a trust anchor, checked below) */
static int rae_nw_tls_begin(RaeNwConnection* c) {
  if (!rae_nw_tls_available()) {
    snprintf(c->error, sizeof c->error, "Windows' TLS (secur32.dll) is not available");
    return 0;
  }
  DWORD flags = SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO |
                (c->insecure || c->anchor ? SCH_CRED_MANUAL_CRED_VALIDATION : SCH_CRED_AUTO_CRED_VALIDATION);
  SCH_CREDENTIALS wanted;
  memset(&wanted, 0, sizeof wanted);
  wanted.dwVersion = SCH_CREDENTIALS_VERSION;
  wanted.dwFlags = flags;
  TimeStamp expires;
  SECURITY_STATUS status = g_rae_nw_sspi->AcquireCredentialsHandleW(
      NULL, (LPWSTR)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL, &wanted, NULL, NULL, &c->credentials, &expires);
  if (status != SEC_E_OK) {
    /* before Windows 10 1809: the older form, with no TLS 1.3 */
    SCHANNEL_CRED older;
    memset(&older, 0, sizeof older);
    older.dwVersion = SCHANNEL_CRED_VERSION;
    older.dwFlags = flags;
    status = g_rae_nw_sspi->AcquireCredentialsHandleW(
        NULL, (LPWSTR)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL, &older, NULL, NULL, &c->credentials, &expires);
  }
  if (status != SEC_E_OK) {
    rae_nw_error_text(c, (DWORD)status);
    return 0;
  }
  c->haveCredentials = 1;
  c->handshaking = 1;
  c->handshakeStart = 1;
  return 1;
}

/* Go on with the handshake over what `in` holds: RAE_NW_OK when it is done, RAE_NW_MORE when it
 * needs more bytes from the server, RAE_NW_REFUSED when it failed (`error` says why) */
static int rae_nw_tls_handshake(RaeNwConnection* c) {
  wchar_t name[256];
  if (!MultiByteToWideChar(CP_UTF8, 0, c->host, -1, name, 256)) name[0] = 0;
  ULONG request = RAE_NW_TLS_FLAGS | (c->insecure || c->anchor ? ISC_REQ_MANUAL_CRED_VALIDATION : 0);
  for (;;) {
    if (c->in.length == 0 && !c->handshakeStart) return RAE_NW_MORE;
    c->handshakeStart = 0;
    SecBuffer input[2] = { { (ULONG)c->in.length, SECBUFFER_TOKEN, c->in.data }, { 0, SECBUFFER_EMPTY, NULL } };
    SecBuffer output[1] = { { 0, SECBUFFER_TOKEN, NULL } };
    SecBufferDesc inputs = { SECBUFFER_VERSION, 2, input };
    SecBufferDesc outputs = { SECBUFFER_VERSION, 1, output };
    ULONG attributes = 0;
    TimeStamp expires;
    SECURITY_STATUS status = g_rae_nw_sspi->InitializeSecurityContextW(
        &c->credentials, c->haveContext ? &c->context : NULL, name, request, 0, 0,
        c->haveContext ? &inputs : NULL, 0, c->haveContext ? NULL : &c->context, &outputs, &attributes, &expires);
    if (status == SEC_E_INCOMPLETE_MESSAGE) return RAE_NW_MORE;
    if (output[0].pvBuffer) {
      rae_nw_append(&c->out, output[0].pvBuffer, output[0].cbBuffer);
      g_rae_nw_sspi->FreeContextBuffer(output[0].pvBuffer);
    }
    if (FAILED(status)) {
      rae_nw_error_text(c, (DWORD)status);
      return RAE_NW_REFUSED;
    }
    c->haveContext = 1;
    /* The server asked for a client certificate; there is none, and the same bytes go in again */
    if (status == SEC_I_INCOMPLETE_CREDENTIALS) continue;
    size_t unused = input[1].BufferType == SECBUFFER_EXTRA ? input[1].cbBuffer : 0;
    rae_nw_consume(&c->in, c->in.length - unused);
    if (status == SEC_E_OK) {
      c->handshaking = 0;
      status = g_rae_nw_sspi->QueryContextAttributesW(&c->context, SECPKG_ATTR_STREAM_SIZES, &c->sizes);
      if (status == SEC_E_OK) return RAE_NW_OK;
      rae_nw_error_text(c, (DWORD)status);
      return RAE_NW_REFUSED;
    }
  }
}

/* Whether `engine` (NULL: the system's own) trusts the server's certificate for this host: 0, or
 * the error. The chain, its dates, its use and the name are all checked. */
static DWORD rae_nw_check_chain(RaeNwConnection* c, HCERTCHAINENGINE engine, PCCERT_CONTEXT server) {
  CERT_CHAIN_PARA wanted;
  memset(&wanted, 0, sizeof wanted);
  wanted.cbSize = sizeof wanted;
  LPSTR usage[1] = { (LPSTR)szOID_PKIX_KP_SERVER_AUTH };
  wanted.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
  wanted.RequestedUsage.Usage.cUsageIdentifier = 1;
  wanted.RequestedUsage.Usage.rgpszUsageIdentifier = usage;
  PCCERT_CHAIN_CONTEXT chain = NULL;
  if (!g_rae_nw_crypt.getChain(engine, server, NULL, server->hCertStore, &wanted, 0, NULL, &chain)) return GetLastError();
  wchar_t name[256];
  if (!MultiByteToWideChar(CP_UTF8, 0, c->host, -1, name, 256)) name[0] = 0;
  SSL_EXTRA_CERT_CHAIN_POLICY_PARA tls;
  memset(&tls, 0, sizeof tls);
  tls.cbSize = sizeof tls;
  tls.dwAuthType = AUTHTYPE_SERVER;
  tls.pwszServerName = name;
  CERT_CHAIN_POLICY_PARA policy;
  memset(&policy, 0, sizeof policy);
  policy.cbSize = sizeof policy;
  policy.pvExtraPolicyPara = &tls;
  CERT_CHAIN_POLICY_STATUS verdict;
  memset(&verdict, 0, sizeof verdict);
  verdict.cbSize = sizeof verdict;
  DWORD error = g_rae_nw_crypt.verifyPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &verdict) ? verdict.dwError
                                                                                              : GetLastError();
  g_rae_nw_crypt.freeChain(chain);
  return error;
}

/* The check of a connection with a trust anchor of its own: the system's store trusts the server's
 * certificate, or the anchor alone does */
static int rae_nw_check_anchor(RaeNwConnection* c) {
  PCCERT_CONTEXT server = NULL;
  SECURITY_STATUS status =
      g_rae_nw_sspi->QueryContextAttributesW(&c->context, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &server);
  if (status != SEC_E_OK || !server) {
    rae_nw_error_text(c, status != SEC_E_OK ? (DWORD)status : (DWORD)SEC_E_NO_CREDENTIALS);
    return 0;
  }
  DWORD error = rae_nw_check_chain(c, NULL, server);
  if (error != 0) {
    HCERTSTORE store = g_rae_nw_crypt.openStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, NULL);
    PCCERT_CONTEXT anchor =
        g_rae_nw_crypt.createCertificate(X509_ASN_ENCODING, c->anchor, (DWORD)c->anchorCount);
    HCERTCHAINENGINE engine = NULL;
    CERT_CHAIN_ENGINE_CONFIG config;
    memset(&config, 0, sizeof config);
    config.cbSize = sizeof config;
    config.hExclusiveRoot = store;
    if (store && anchor && g_rae_nw_crypt.addToStore(store, anchor, CERT_STORE_ADD_ALWAYS, NULL) &&
        g_rae_nw_crypt.createEngine(&config, &engine)) {
      error = rae_nw_check_chain(c, engine, server);
      g_rae_nw_crypt.freeEngine(engine);
    }
    if (anchor) g_rae_nw_crypt.freeCertificate(anchor);
    if (store) g_rae_nw_crypt.closeStore(store, 0);
  }
  g_rae_nw_crypt.freeCertificate(server);
  if (error == 0) return 1;
  rae_nw_error_text(c, error);
  return 0;
}

/* Decrypt what `in` holds into `plain`: RAE_NW_OK (more may come), RAE_NW_ENDED when the server
 * ended the TLS stream, RAE_NW_REFUSED on an error */
static int rae_nw_tls_decrypt(RaeNwConnection* c) {
  while (c->in.length > 0 || c->handshakeStart) {
    if (c->handshaking) {
      int step = rae_nw_tls_handshake(c);
      if (step == RAE_NW_MORE) return RAE_NW_OK;
      if (step != RAE_NW_OK) return step;
      continue;
    }
    SecBuffer buffers[4] = { { (ULONG)c->in.length, SECBUFFER_DATA, c->in.data }, { 0, SECBUFFER_EMPTY, NULL },
                             { 0, SECBUFFER_EMPTY, NULL }, { 0, SECBUFFER_EMPTY, NULL } };
    SecBufferDesc message = { SECBUFFER_VERSION, 4, buffers };
    SECURITY_STATUS status = g_rae_nw_sspi->DecryptMessage(&c->context, &message, 0, NULL);
    if (status == SEC_E_INCOMPLETE_MESSAGE) return RAE_NW_OK;
    if (FAILED(status)) {
      rae_nw_error_text(c, (DWORD)status);
      return RAE_NW_REFUSED;
    }
    size_t unused = 0;
    for (int i = 0; i < 4; i++) {
      if (buffers[i].BufferType == SECBUFFER_DATA) rae_nw_append(&c->plain, buffers[i].pvBuffer, buffers[i].cbBuffer);
      if (buffers[i].BufferType == SECBUFFER_EXTRA) unused = buffers[i].cbBuffer;
    }
    rae_nw_consume(&c->in, c->in.length - unused);
    if (status == SEC_I_CONTEXT_EXPIRED) return RAE_NW_ENDED;
    /* A handshake message after the handshake (TLS 1.3's session tickets and new keys, TLS 1.2's
     * renegotiation): it is what `in` starts with now, or the client is to begin */
    if (status == SEC_I_RENEGOTIATE) {
      c->handshaking = 1;
      c->handshakeStart = 1;
    }
  }
  return RAE_NW_OK;
}

/* Encrypt `count` bytes onto the end of `out` */
static int rae_nw_tls_encrypt(RaeNwConnection* c, const uint8_t* bytes, size_t count) {
  while (count > 0) {
    size_t part = count < c->sizes.cbMaximumMessage ? count : c->sizes.cbMaximumMessage;
    if (!rae_nw_reserve(&c->out, c->sizes.cbHeader + part + c->sizes.cbTrailer)) return 0;
    uint8_t* at = c->out.data + c->out.length;
    memcpy(at + c->sizes.cbHeader, bytes, part);
    SecBuffer buffers[4] = { { c->sizes.cbHeader, SECBUFFER_STREAM_HEADER, at },
                             { (ULONG)part, SECBUFFER_DATA, at + c->sizes.cbHeader },
                             { c->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, at + c->sizes.cbHeader + part },
                             { 0, SECBUFFER_EMPTY, NULL } };
    SecBufferDesc message = { SECBUFFER_VERSION, 4, buffers };
    SECURITY_STATUS status = g_rae_nw_sspi->EncryptMessage(&c->context, 0, &message, 0);
    if (status != SEC_E_OK) {
      rae_nw_error_text(c, (DWORD)status);
      return 0;
    }
    c->out.length += buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer;
    bytes += part;
    count -= part;
  }
  return 1;
}

#endif
