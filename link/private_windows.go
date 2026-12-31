package main

import "golang.org/x/sys/windows"

// makePrivate lets only this user read a file. Go's file modes do not do that on Windows, and a
// program that runs as administrator would not even own its new files.
func makePrivate(path string) error {
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil {
		return err
	}
	owner := user.User.Sid
	descriptor, err := windows.SecurityDescriptorFromString("D:P(A;;FA;;;" + owner.String() + ")")
	if err != nil {
		return err
	}
	access, _, err := descriptor.DACL()
	if err != nil {
		return err
	}
	return windows.SetNamedSecurityInfo(path, windows.SE_FILE_OBJECT,
		windows.OWNER_SECURITY_INFORMATION|windows.DACL_SECURITY_INFORMATION|windows.PROTECTED_DACL_SECURITY_INFORMATION,
		owner, nil, access, nil)
}
