# PS4 KBM Auto-Switcher (GoldHEN Plugin)

إضافة GoldHEN تلقائية لأجهزة **PS4 11.02** تعمل داخل واجهة السوني الرئيسية (`NPXS20001 / SceShellUI`) وتبدّل ملف برنامج KBM تلقائياً في الحالتين:

1. **عند تشغيل لعبة** (مثل `CUSA15240`):
   `/data/kbm/profiles/<TITLE_ID>.ini`  --->  `/data/kbm/config.ini`
2. **عند الخروج من اللعبة والعودة إلى واجهة السوني الرئيسية**:
   `/data/kbm/aaa/config.ini`  --->  `/data/kbm/config.ini`

---

## طريقة التحويل إلى ملف PRX عبر GitHub (السحب والإفلات)

1. فك ضغط هذا الملف على جهازك.
2. أنشئ مستودعاً جديداً (New Repository) على حسابك في GitHub.
3. اضغط **Add file** ثم **Upload files** واسحب جميع الملفات والمجلدات (بما فيها مجلد `.github`) وأفلتها ثم اضغط **Commit changes**.
   - **ملاحظة:** إذا كان نظامك يخفي مجلد `.github` عند السحب، افتح تبويب **Actions** في المستودع واختر **set up a workflow yourself** ثم أنشئ ملف `build-prx.yml` والصق بداخله محتوى `.github/workflows/build-prx.yml`.
4. افتح تبويب **Actions** في GitHub، وانتظر انتهاء البناء (Build)، ثم نزّل ملف `kbm_auto_switcher-prx` من قسم **Artifacts** في الأسفل وفك ضغطه للحصول على `kbm_auto_switcher.prx`.

---

## طريقة التركيب على PS4 11.02

1. انسخ `kbm_auto_switcher.prx` إلى جهاز PS4 داخل المسار:
   `/data/GoldHEN/plugins/kbm_auto_switcher.prx`
2. أضف القسم التالي داخل ملف `/data/GoldHEN/plugins.ini` (أو استخدم الملف المرفق):
   `[NPXS20001]`
   `/data/GoldHEN/plugins/kbm_auto_switcher.prx`
   *(مهم: `NPXS20001` هو رمز واجهة السوني الرئيسية لتستمر الإضافة بالعمل حتى بعد خروجك من أي لعبة).*
3. ضع ملفات ألعابك المعدّلة داخل:
   `/data/kbm/profiles/` (مثال: `/data/kbm/profiles/CUSA15240.ini`)
   وضع ملف واجهة السوني الرئيسية في:
   `/data/kbm/aaa/config.ini`
4. فعّل **Plugins Loader** من إعدادات GoldHEN على PS4.
