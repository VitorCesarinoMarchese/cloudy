package main

import (
	"path/filepath"
	"testing"

	"golang.org/x/sys/windows"
)

func TestSavedFilesArePrivate(t *testing.T) {
	path := filepath.Join(t.TempDir(), "key")
	if err := save(path, []byte("secret")); err != nil {
		t.Fatal(err)
	}
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		t.Fatal(err)
	}
	security, err := windows.GetNamedSecurityInfo(path, windows.SE_FILE_OBJECT,
		windows.OWNER_SECURITY_INFORMATION|windows.DACL_SECURITY_INFORMATION)
	if err != nil {
		t.Fatal(err)
	}
	if owner, _, err := security.Owner(); err != nil || !owner.Equals(user.User.Sid) {
		t.Fatalf("wrong owner in %v: %v", security, err)
	}
	if access, _, err := security.DACL(); err != nil || access == nil || access.AceCount != 1 {
		t.Fatalf("others have access in %v: %v", security, err)
	}
}
