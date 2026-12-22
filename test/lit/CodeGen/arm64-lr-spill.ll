; Once the prologue has saved x30, the register allocator uses it like any
; other caller-saved register. Here a pointer loaded from a struct passed by
; reference (a1.f3[0] of a goc.abi function, possibly a Go stack address)
; lands in x30 and is spilled across grow(): the frame-address repair after
; the call must move that spill slot. (Reduced from test/e2e/gostruct seed 1
; on the stack-moving runtime, darwin/arm64.)
; RUN: %goc-llc -O2 -relocation-model=static -mtriple=aarch64-unknown-linux-gnu \
; RUN:   -mattr=+reserve-x28 -frame-pointer=all -disable-tail-calls \
; RUN:   -function-sections -goc-profile=goabi1-arm64 -goc-tables %t.tables.s %s -o - \
; RUN:   | FileCheck %s

; CHECK-LABEL: f11.impl:
; CHECK: ldr x30, [x{{[0-9]+}}, #16]
; CHECK: str x30, [sp, #[[SLOT:[0-9]+]]] // 8-byte Folded Spill
; CHECK: bl grow
; CHECK-NEXT: .Lgoc_ret{{[0-9]+}}:
; CHECK: b.ne [[FIX:\.LBB0_[0-9]+]]
; CHECK: [[FIX]]:
; CHECK-NOT: {{^}}.LBB
; CHECK: ldr x11, [sp, #[[SLOT]]]
; CHECK-NOT: {{^}}.LBB
; CHECK: str x11, [sp, #[[SLOT]]]

target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-gnu"

%struct.s68 = type { i64, double, [3 x double], i64 }

@goc_gostruct_bad = internal global i32 0, align 4
@.str = private unnamed_addr constant [424 x i8] c"goc.abi|{48,8,!:i64@0,f64@8,f64@16,f64@24,f64@32,i64@40}|{72,8,!:i16@0,i8@2,i8@3,i8@4,i8@5,i8@6,i8@7,i8@8,i8@9,i8@10,f32@12,i8@16,i8@17,f32@24,i1@28,i8@29,f64@32,f32@40,i1@44,i8@45,f64@48,f32@56,i1@60,i8@61,f64@64}|{120,8,!:i32@0,i32@4,p@8,p@16,p@24,p@32,p@40,p@48,p@56,p@64,p@72,p@80,p@88,p@96,p@104,p@112}|{24,8,!:i16@0,i16@2,i16@4,i16@6,f32@8,p@16}|{2,2:i16@0}|f32|{24,4,!:i8@0,f32@4,f32@8,f32@12,f32@16,f32@20}|i8|i8|i8\00", section "llvm.metadata"
@.str.1 = private unnamed_addr constant [5 x i8] c"r3.c\00", section "llvm.metadata"
@llvm.global.annotations = appending global [1 x { ptr, ptr, ptr, i32, ptr }] [{ ptr, ptr, ptr, i32, ptr } { ptr @f11.impl, ptr @.str, ptr @.str.1, i32 88, ptr null }], section "llvm.metadata"

; Function Attrs: mustprogress nofree norecurse noredzone nosync nounwind willreturn memory(read, argmem: none, inaccessiblemem: none)

; Function Attrs: mustprogress nofree norecurse noredzone nosync nounwind willreturn memory(none)

; Function Attrs: nofree noredzone nounwind
define dso_local void @f11.impl(ptr dead_on_unwind noalias nocapture writable writeonly sret(%struct.s68) align 8 %0, ptr nocapture noundef readonly %1, ptr nocapture noundef readonly %2, ptr nocapture noundef readonly %3, i64 %4, float %5, ptr nocapture readnone %6, i8 %7, i8 %8, i8 %9) #2 {
  %goc.oldfp = alloca i64, align 8, !goc.root !6
  %11 = getelementptr inbounds i8, ptr %1, i64 28
  %12 = load i8, ptr %11, align 4, !range !7, !noundef !8
  %narrow = mul nuw nsw i8 %12, 31
  %13 = zext nneg i8 %narrow to i64
  %14 = add nuw nsw i64 %13, 10571
  %15 = getelementptr inbounds i8, ptr %2, i64 8
  %16 = load ptr, ptr %15, align 8
  %.not = icmp eq ptr %16, null
  br i1 %.not, label %19, label %17

17:                                               ; preds = %10
  %18 = load i64, ptr %16, align 8
  br label %19

19:                                               ; preds = %17, %10
  %20 = phi i64 [ %18, %17 ], [ 9, %10 ]
  %21 = add i64 %14, %20
  %22 = mul i64 %21, 31
  %23 = getelementptr inbounds i8, ptr %2, i64 16
  %24 = load ptr, ptr %23, align 8
  %.not65 = icmp eq ptr %24, null
  br i1 %.not65, label %27, label %25

25:                                               ; preds = %19
  %26 = load i64, ptr %24, align 8
  br label %27

27:                                               ; preds = %25, %19
  %28 = phi i64 [ %26, %25 ], [ 9, %19 ]
  %29 = add i64 %28, %22
  %30 = mul i64 %29, 31
  %31 = getelementptr inbounds i8, ptr %2, i64 24
  %32 = load ptr, ptr %31, align 8
  %.not66 = icmp eq ptr %32, null
  br i1 %.not66, label %35, label %33

33:                                               ; preds = %27
  %34 = load i64, ptr %32, align 8
  br label %35

35:                                               ; preds = %33, %27
  %36 = phi i64 [ %34, %33 ], [ 9, %27 ]
  %37 = add i64 %36, %30
  %38 = mul i64 %37, 31
  %39 = getelementptr inbounds i8, ptr %2, i64 32
  %40 = load ptr, ptr %39, align 8
  %.not67 = icmp eq ptr %40, null
  br i1 %.not67, label %43, label %41

41:                                               ; preds = %35
  %42 = load i64, ptr %40, align 8
  br label %43

43:                                               ; preds = %41, %35
  %44 = phi i64 [ %42, %41 ], [ 9, %35 ]
  %45 = add i64 %44, %38
  %46 = mul i64 %45, 31
  %47 = getelementptr inbounds i8, ptr %2, i64 40
  %48 = load ptr, ptr %47, align 8
  %.not68 = icmp eq ptr %48, null
  br i1 %.not68, label %51, label %49

49:                                               ; preds = %43
  %50 = load i64, ptr %48, align 8
  br label %51

51:                                               ; preds = %49, %43
  %52 = phi i64 [ %50, %49 ], [ 9, %43 ]
  %53 = add i64 %52, %46
  %54 = mul i64 %53, 31
  %55 = getelementptr inbounds i8, ptr %2, i64 48
  %56 = load ptr, ptr %55, align 8
  %.not69 = icmp eq ptr %56, null
  br i1 %.not69, label %59, label %57

57:                                               ; preds = %51
  %58 = load i64, ptr %56, align 8
  br label %59

59:                                               ; preds = %57, %51
  %60 = phi i64 [ %58, %57 ], [ 9, %51 ]
  %61 = add i64 %60, %54
  %62 = mul i64 %61, 31
  %63 = getelementptr i8, ptr %2, i64 56
  %64 = load ptr, ptr %63, align 8
  %.not70 = icmp eq ptr %64, null
  br i1 %.not70, label %67, label %65

65:                                               ; preds = %59
  %66 = load i64, ptr %64, align 8
  br label %67

67:                                               ; preds = %65, %59
  %68 = phi i64 [ %66, %65 ], [ 9, %59 ]
  %69 = add i64 %68, %62
  %70 = mul i64 %69, 31
  %71 = getelementptr i8, ptr %2, i64 64
  %72 = load ptr, ptr %71, align 8
  %.not71 = icmp eq ptr %72, null
  br i1 %.not71, label %75, label %73

73:                                               ; preds = %67
  %74 = load i64, ptr %72, align 8
  br label %75

75:                                               ; preds = %73, %67
  %76 = phi i64 [ %74, %73 ], [ 9, %67 ]
  %77 = add i64 %76, %70
  %78 = mul i64 %77, 31
  %79 = getelementptr i8, ptr %2, i64 72
  %80 = load ptr, ptr %79, align 8
  %.not72 = icmp eq ptr %80, null
  br i1 %.not72, label %83, label %81

81:                                               ; preds = %75
  %82 = load i64, ptr %80, align 8
  br label %83

83:                                               ; preds = %81, %75
  %84 = phi i64 [ %82, %81 ], [ 9, %75 ]
  %85 = add i64 %84, %78
  %86 = mul i64 %85, 31
  %87 = getelementptr inbounds i8, ptr %2, i64 80
  %88 = load ptr, ptr %87, align 8
  %.not73 = icmp eq ptr %88, null
  br i1 %.not73, label %91, label %89

89:                                               ; preds = %83
  %90 = load i64, ptr %88, align 8
  br label %91

91:                                               ; preds = %89, %83
  %92 = phi i64 [ %90, %89 ], [ 9, %83 ]
  %93 = add i64 %92, %86
  %94 = mul i64 %93, 31
  %95 = getelementptr inbounds i8, ptr %2, i64 88
  %96 = load ptr, ptr %95, align 8
  %.not74 = icmp eq ptr %96, null
  br i1 %.not74, label %99, label %97

97:                                               ; preds = %91
  %98 = load i64, ptr %96, align 8
  br label %99

99:                                               ; preds = %97, %91
  %100 = phi i64 [ %98, %97 ], [ 9, %91 ]
  %101 = add i64 %100, %94
  %102 = mul i64 %101, 31
  %103 = getelementptr inbounds i8, ptr %2, i64 96
  %104 = load ptr, ptr %103, align 8
  %.not75 = icmp eq ptr %104, null
  br i1 %.not75, label %107, label %105

105:                                              ; preds = %99
  %106 = load i64, ptr %104, align 8
  br label %107

107:                                              ; preds = %105, %99
  %108 = phi i64 [ %106, %105 ], [ 9, %99 ]
  %109 = add i64 %108, %102
  %110 = mul i64 %109, 31
  %111 = getelementptr inbounds i8, ptr %2, i64 104
  %112 = load ptr, ptr %111, align 8
  %.not76 = icmp eq ptr %112, null
  br i1 %.not76, label %115, label %113

113:                                              ; preds = %107
  %114 = load i64, ptr %112, align 8
  br label %115

115:                                              ; preds = %113, %107
  %116 = phi i64 [ %114, %113 ], [ 9, %107 ]
  %117 = add i64 %116, %110
  %118 = mul i64 %117, 31
  %119 = getelementptr i8, ptr %3, i64 6
  %120 = load i16, ptr %119, align 2
  %121 = zext i16 %120 to i64
  %122 = add i64 %118, %121
  %123 = mul i64 %122, 31
  %124 = getelementptr inbounds i8, ptr %3, i64 8
  %125 = load float, ptr %124, align 8
  %126 = fptosi float %125 to i64
  %127 = add i64 %123, %126
  %128 = mul i64 %127, 31
  %129 = getelementptr inbounds i8, ptr %3, i64 16
  %130 = load ptr, ptr %129, align 8
  %.not77 = icmp eq ptr %130, null
  br i1 %.not77, label %133, label %131

131:                                              ; preds = %115
  %132 = load i64, ptr %130, align 8
  br label %133

133:                                              ; preds = %131, %115
  %134 = phi i64 [ %132, %131 ], [ 9, %115 ]
  %135 = add i64 %134, %128
  %136 = lshr i64 %135, 3
  %137 = and i64 %136, 1023
  %138 = uitofp nneg i64 %137 to double
  %139 = getelementptr inbounds i8, ptr %0, i64 16
  store double %138, ptr %139, align 8
  %140 = call i32 @grow(i32 noundef 23) #6
  br i1 %.not65, label %143, label %141

141:                                              ; preds = %133
  %142 = load i64, ptr %24, align 8
  br label %143

143:                                              ; preds = %141, %133
  %144 = phi i64 [ %142, %141 ], [ 9, %133 ]
  %145 = mul i64 %144, 31
  %146 = add i64 %145, 10571
  br i1 %.not66, label %149, label %147

147:                                              ; preds = %143
  %148 = load i64, ptr %32, align 8
  br label %149

149:                                              ; preds = %147, %143
  %150 = phi i64 [ %148, %147 ], [ 9, %143 ]
  %151 = add i64 %146, %150
  %152 = mul i64 %151, 31
  br i1 %.not67, label %155, label %153

153:                                              ; preds = %149
  %154 = load i64, ptr %40, align 8
  br label %155

155:                                              ; preds = %153, %149
  %156 = phi i64 [ %154, %153 ], [ 9, %149 ]
  %157 = add i64 %156, %152
  %158 = mul i64 %157, 31
  br i1 %.not68, label %161, label %159

159:                                              ; preds = %155
  %160 = load i64, ptr %48, align 8
  br label %161

161:                                              ; preds = %159, %155
  %162 = phi i64 [ %160, %159 ], [ 9, %155 ]
  %163 = add i64 %162, %158
  %164 = mul i64 %163, 31
  br i1 %.not69, label %167, label %165

165:                                              ; preds = %161
  %166 = load i64, ptr %56, align 8
  br label %167

167:                                              ; preds = %165, %161
  %168 = phi i64 [ %166, %165 ], [ 9, %161 ]
  %169 = add i64 %168, %164
  %170 = mul i64 %169, 31
  br i1 %.not70, label %173, label %171

171:                                              ; preds = %167
  %172 = load i64, ptr %64, align 8
  br label %173

173:                                              ; preds = %171, %167
  %174 = phi i64 [ %172, %171 ], [ 9, %167 ]
  %175 = add i64 %174, %170
  %176 = mul i64 %175, 31
  br i1 %.not71, label %179, label %177

177:                                              ; preds = %173
  %178 = load i64, ptr %72, align 8
  br label %179

179:                                              ; preds = %177, %173
  %180 = phi i64 [ %178, %177 ], [ 9, %173 ]
  %181 = add i64 %180, %176
  %182 = mul i64 %181, 31
  br i1 %.not72, label %185, label %183

183:                                              ; preds = %179
  %184 = load i64, ptr %80, align 8
  br label %185

185:                                              ; preds = %183, %179
  %186 = phi i64 [ %184, %183 ], [ 9, %179 ]
  %187 = add i64 %186, %182
  %188 = mul i64 %187, 31
  br i1 %.not73, label %191, label %189

189:                                              ; preds = %185
  %190 = load i64, ptr %88, align 8
  br label %191

191:                                              ; preds = %189, %185
  %192 = phi i64 [ %190, %189 ], [ 9, %185 ]
  %193 = add i64 %192, %188
  %194 = mul i64 %193, 31
  br i1 %.not74, label %197, label %195

195:                                              ; preds = %191
  %196 = load i64, ptr %96, align 8
  br label %197

197:                                              ; preds = %195, %191
  %198 = phi i64 [ %196, %195 ], [ 9, %191 ]
  %199 = add i64 %198, %194
  %200 = mul i64 %199, 31
  br i1 %.not75, label %203, label %201

201:                                              ; preds = %197
  %202 = load i64, ptr %104, align 8
  br label %203

203:                                              ; preds = %201, %197
  %204 = phi i64 [ %202, %201 ], [ 9, %197 ]
  %205 = add i64 %204, %200
  %206 = mul i64 %205, 31
  br i1 %.not76, label %209, label %207

207:                                              ; preds = %203
  %208 = load i64, ptr %112, align 8
  br label %209

209:                                              ; preds = %207, %203
  %210 = phi i64 [ %208, %207 ], [ 9, %203 ]
  %211 = add i64 %210, %206
  %212 = mul i64 %211, 31
  %213 = add i64 %212, %121
  %214 = mul i64 %213, 31
  %215 = add i64 %214, %126
  %216 = mul i64 %215, 31
  br i1 %.not77, label %219, label %217

217:                                              ; preds = %209
  %218 = load i64, ptr %130, align 8
  br label %219

219:                                              ; preds = %217, %209
  %220 = phi i64 [ %218, %217 ], [ 9, %209 ]
  %221 = add i64 %220, %216
  %.not91 = icmp eq i64 %221, %135
  br i1 %.not91, label %223, label %222

222:                                              ; preds = %219
  store i32 11, ptr @goc_gostruct_bad, align 4
  br label %223

223:                                              ; preds = %222, %219
  br i1 %.not, label %227, label %224

224:                                              ; preds = %223
  %225 = load i64, ptr %16, align 8
  %226 = add i64 %225, 1
  store i64 %226, ptr %16, align 8
  br label %227

227:                                              ; preds = %224, %223
  %228 = getelementptr inbounds i8, ptr %2, i64 112
  %229 = load ptr, ptr %228, align 8
  %.not93 = icmp eq ptr %229, null
  br i1 %.not93, label %233, label %230

230:                                              ; preds = %227
  %231 = load i64, ptr %229, align 8
  %232 = add i64 %231, 1
  store i64 %232, ptr %229, align 8
  br label %233

233:                                              ; preds = %230, %227
  %234 = load ptr, ptr %129, align 8
  %.not94 = icmp eq ptr %234, null
  br i1 %.not94, label %238, label %235

235:                                              ; preds = %233
  %236 = load i64, ptr %234, align 8
  %237 = add i64 %236, 1
  store i64 %237, ptr %234, align 8
  br label %238

238:                                              ; preds = %235, %233
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #3

; Function Attrs: nofree noinline noredzone nounwind memory(inaccessiblemem: readwrite)
declare i32 @grow(i32 noundef)

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #3

; Function Attrs: nocallback nofree nosync willreturn
declare void @llvm.experimental.stackmap(i64, i32, ...) #5

attributes #0 = { mustprogress nofree norecurse noredzone nosync nounwind willreturn memory(read, argmem: none, inaccessiblemem: none) "disable-tail-calls"="true" "frame-pointer"="all" "no-realign-stack" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+reserve-x18,+reserve-x28,+v8a,-fmv,-outline-atomics" }
attributes #1 = { mustprogress nofree norecurse noredzone nosync nounwind willreturn memory(none) "disable-tail-calls"="true" "frame-pointer"="all" "no-realign-stack" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+reserve-x18,+reserve-x28,+v8a,-fmv,-outline-atomics" }
attributes #2 = { nofree noredzone nounwind "disable-tail-calls"="true" "frame-pointer"="all" "no-realign-stack" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+reserve-x18,+reserve-x28,+v8a,-fmv,-outline-atomics" }
attributes #3 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #4 = { nofree noinline noredzone nounwind memory(inaccessiblemem: readwrite) "disable-tail-calls"="true" "frame-pointer"="all" "no-realign-stack" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+reserve-x18,+reserve-x28,+v8a,-fmv,-outline-atomics" }
attributes #5 = { nocallback nofree nosync willreturn }
attributes #6 = { noredzone }
attributes #7 = { nounwind }

!llvm.module.flags = !{!2, !3, !4}

!2 = !{i32 1, !"wchar_size", i32 4}
!3 = !{i32 7, !"frame-pointer", i32 2}
!4 = !{i32 2, !"goc.color.schema", !"annotate+!goc.color;v0.2.2"}
!6 = !{!"oldfp"}
!7 = !{i8 0, i8 2}
!8 = !{}
!9 = !{!"sptr"}
!10 = !{!"stack"}
