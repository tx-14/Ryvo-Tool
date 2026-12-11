<p align="center">
  <img src="assets/paner-source.png" width="820" alt="Ryvo Tool v1.1.10 banner">
</p>

# Ryvo Tool — الإصدار 1.1.10

تعديل رسوم وإدخال وشبكة لمحاكي BlueStacks (فري فاير)، على شكل ملف `dinput8.dll`.
المطوّر: **tx14**

- GitHub: https://github.com/tx-14
- Discord: https://discord.gg/gXu2uyXFx

> يعيد توجيه ملف الإدخال الحقيقي من النظام، ويعترض مكالمات OpenGL لخفض كلفة الرسم (FPS أعلى وتشويه أقل)، ويُثبّت حركة الماوس، ويخفّف زمن استجابة الشبكة على المضيف.

## التثبيت

1. أغلق BlueStacks تمامًا.
2. انسخ `dinput8.dll` و`tx14Graphico.ini` بجانب `HD-Player.exe` (مثال: `C:\Program Files\BlueStacks_msi5\`) — **ليس** داخل `System32` أبدًا.
3. شغّل BlueStacks. يُقرأ ملف الإعداد عند التحميل، وأي تعديل لاحق عليه يُطبَّق فورًا دون إعادة تشغيل.
4. السجل: `XAdyoGraphico.log` بجانب الـDLL. ملخص الجلسة عند الإغلاق الطبيعي: `tx14_session_stats.json`.

بدل الخطوات اليدوية يمكنك تشغيل المثبّت الذكي (يكشف معمارية المحاكي وينسخ احتياطيًا ويتحقق من البصمة):

```
powershell -ExecutionPolicy Bypass -File .\install.ps1
powershell -ExecutionPolicy Bypass -File .\install.ps1 -Uninstall
```

## أي حزمة تناسب جهازك؟

| الحزمة | المعمارية | الرسم | ملاحظة |
|---|---|---|---|
| `ryvo-tool-v1.1.10-x64-OpenGL-Standard-Bluestacks5.zip` | ‏64-بت | OpenGL | الافتراضية لـBlueStacks 5 ‏(Pie64) |
| `ryvo-tool-v1.1.10-x86-32bit-OpenGL-Standard.zip` | ‏32-بت | OpenGL | لتطبيقات وBlueStacks ‏32-بت فقط — الخلط بين المعماريات يكسر الإقلاع (`0xc000007b`) |
| `ryvo-tool-v1.1.10-x64-DirectX-Vulkan-InputNetwork.zip` | ‏64-بت | DirectX/Vulkan | نفس الـDLL: ميزتا الإدخال والشبكة تعملان، وميزات الجرافيك OpenGL فقط |
| `ryvo-tool-v1.1.10-x64-OpenGL-StrongPC-DiscreteGPU.zip` | ‏64-بت | OpenGL | إعداد جودة-أولًا للأجهزة القوية (نفس DLL) |

## ماذا يفعل؟

**الجرافيك:**
- ‏Bias طبقتان: الأنسجة العملاقة (≥`LargeTexSize`) تأخذ `BiasLarge`، ومتوسطات العالم تأخذ `Bias`، والواجهة والخطوط تبقى حادة (`UIBias=0`).
- إطفاء MSAA كليًا: حظر الحالة القديمة + كلامب تخصيصات الأسطح متعددة العينات إلى عينة واحدة.
- كلامب التباين المتباين (Aniso) إلى 1×، وتحويل Trilinear إلى Bilinear، وإطفاء Dither والتنعيم.
- الضباب والإضاءة يبقيان **مفعّلين** افتراضيًا للحفاظ على عمق المشهد.
- **منظّم تكيّفي** (`Adaptive=1`): يرفع الـBias تدريجيًا عندما يهبط FPS تحت `AdaptiveMinFps` حتى `AdaptiveMaxBias`، ويعيده عندما يتحسن — جودة تلقائية متوازنة.

**الإدخال (الإيم):**
- فلتر متماثل على المحورين (Deadzone + تنعيم EMA) على مسارات الماوس الثلاثة قبل تحويلها للمسات.
- تنعيم **معتمد على الزمن**‏ (`dt`) لسلاسة ثابتة مهما تغيّر معدل الاستطلاع.
- كسبان معايرة `HGain/VGain` (افتراضي 1.0/1.0 = محايد).
- وضع **LowLatency** ‏(`LowLatency=1`): يلغي تأخير التنعيم كليًا لالتقاط أسرع للضغطات، ويرفع أولوية خيوط الإدخال، ويقلّل تداخل الخلفية — مقايضة: إيم أقل سلاسة لكنه أسرع استجابة.
- بدون أي منطق هدف أو تعويض ارتداد أو أتمتة إطلاق.

**الشبكة:**
- ‏`TCP_NODELAY` على سوكتات TCP فقط (تُتخطى UDP عمدًا: الخيار غير صالح عليها ويسبب خطأ 10022؛ وحركة اللعبة غالبًا UDP فلا تتغير بنفسها) + دقة مؤقّت 1ms. الحزم لا تُعدَّل ولا تُؤخَّر؛ فقط عدّادات في السجل (`nodelayApplied` / `nodelaySkippedNonTcp`). الـ DNS يُتحقق منه عند كل إقلاع: المحلّل الحالي العامل يُبقى كما هو (وعنوان IPv6 لا يُستبدل أبدًا)، ولا يُكتب بديل إلا بعد قياس عمله فعليًا — لا يوجد فرض قسري لأي محلّل.

## الإعدادات (`tx14Graphico.ini`)

أهم المفاتيح: `Bias` ‏(1.50) · ‏`BiasLarge` ‏(2.00) · ‏`LargeTexSize` ‏(768) · ‏`Adaptive` ‏(0 — اختياري، التفاصيل ثابتة افتراضيًا) · ‏`DisableMsaaClamp` ‏(1) · ‏`Smooth` ‏(0.03) · ‏`HGain/VGain` ‏(1.0) · ‏`Enabled` للشبكة (0 في الـ INI المشحون — فعّله من زر Ping في الواجهة). القيم الناقصة أو غير الصالحة (بما فيها `NaN`) ترجع للافتراضيات بأمان، وأي تعديل على الملف يُعاد تحميله فورًا.

## البناء

```
powershell -ExecutionPolicy Bypass -File build.ps1       (x64)
powershell -ExecutionPolicy Bypass -File build-x86.ps1   (x86)
powershell -ExecutionPolicy Bypass -File .\test\build-tests.ps1 -RunPure
powershell -ExecutionPolicy Bypass -File .\package.ps1   (حزم الإصدار الأربعة)
```

سلسلة الأدوات عبر `-ToolchainRoot` أو `$env:RYVO_TOOLCHAIN` (وإلا تُكتشف التخطيطات الشائعة تلقائيًا)، وMinHook ‏(1.3.3) مضمّن في `third_party\minhook`.

## تنبيه

ملف غير موقّع رقميًا وقد يخالف شروط اللعبة/المحاكي ويؤدي للحظر — اختبره على حساب غير أساسي واحتفظ بنسخة احتياطية دائمًا.
