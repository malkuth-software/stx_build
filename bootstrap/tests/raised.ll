; Built with the private compiler and STX_STUDY=raise, the second load and the square belong
; above the branch, and must still be there after LLVM's sinking pass.
target triple = "aarch64-unknown-linux-gnu"
define i64 @raised(ptr nonnull align 8 dereferenceable(64) %p, i64 %x, i64 %y) nounwind {
entry:
  %w = getelementptr i64, ptr %p, i64 3
  %a = load i64, ptr %w, align 8
  %b = mul i64 %a, %y
  %t = icmp ult i64 %b, %x
  br i1 %t, label %then, label %out
then:
  %q = getelementptr i64, ptr %p, i64 5
  %c = load i64, ptr %q, align 8
  %d = mul i64 %x, %x
  %e = add i64 %c, %d
  call void @use(i64 %e)
  ret i64 %x
out:
  ret i64 0
}
declare void @use(i64)
