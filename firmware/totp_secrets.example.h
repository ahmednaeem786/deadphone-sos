#pragma once

// Copy this file to keys/totp_secrets.h (gitignored!) and add your Base32
// TOTP secrets (exported from Google Authenticator or 2FA setup).
// NEVER commit keys/totp_secrets.h to Git.

#define TOTP_PIN "1234"

struct TotpAccount {
  const char *name;
  const char *base32Secret;
};

static const TotpAccount TOTP_ACCOUNTS[] = {
  // Example RFC 6238 test account (replace with your real Base32 secrets!)
  { "Demo 2FA", "JBSWY3DPEHPK3PXP" },
};
