#include "ui.h"

#include <stdint.h>

/* One catalog for every supported locale. Components call i18n_tr() through
 * the macros at the end of ui.h, so a screen never branches on language. */
typedef struct translation {
    const char *en;
    const char *fa;
} translation;

static const translation kCatalog[] = {
    {"Library", "کتابخانه"},
    {"All documents", "همهٔ سندها"},
    {"Inbox", "صندوق ورودی"},
    {"Recent", "اخیر"},
    {"Trash", "زباله‌دان"},
    {"Storage", "فضای ذخیره‌سازی"},
    {"Categories", "دسته‌ها"},
    {"Tags", "برچسب‌ها"},
    {"Tag", "برچسب"},
    {"Category", "دسته"},
    {"Uncategorized", "بدون دسته"},
    {"New category", "دستهٔ تازه"},
    {"Tags appear as you add them.", "برچسب‌ها با افزودن آن‌ها پدیدار می‌شوند."},
    {"No tags yet.", "هنوز برچسبی نیست."},
    {"All", "همه"},
    {"Title", "عنوان"},
    {"Type", "نوع"},
    {"Added", "افزوده‌شده"},
    {"Size", "اندازه"},
    {"Documents", "سندها"},
    {"Document", "سند"},
    {"Tab", "زبانه"},
    {"Tabs", "زبانه‌ها"},
    {"dropped file(s)", "پروندهٔ رهاشده"},
    {"Library ready", "کتابخانه آماده است"},
    {"Library switched to", "کتابخانه تغییر کرد به"},
    {"No documents match", "هیچ سندی مطابقت ندارد"},
    {"Try different words or clear the filters.", "واژه‌های دیگری را بیازمایید یا صافی‌ها را پاک کنید."},
    {"Clear", "پاک کردن"},
    {"Create PDF", "ساخت PDF"},
    {"A4", "A4"},
    {"A3", "A3"},
    {"A5", "A5"},
    {"Letter", "لتر"},
    {"Legal", "حقوقی"},
    {"PDF", "PDF"},
    {"{title} {date} {page} {pages}", "نشانه‌ها: {title} {date} {page} {pages}"},

    {"Create a PDF from images", "ساخت PDF از تصاویر"},
    {"Import", "درون‌ریزی"},
    {"Import documents", "درون‌ریزی سندها"},
    {"Import queued", "درون‌ریزی در صف قرار گرفت"},
    {"Import finished", "درون‌ریزی پایان یافت"},
    {"Importing", "در حال درون‌ریزی"},
    {"Importing…", "در حال درون‌ریزی…"},
    {"Drop files to import", "پرونده‌ها را برای درون‌ریزی رها کنید"},
    {"PDF, images, text and any other file is stored safely",
     "PDF، تصویر، متن و هر پروندهٔ دیگری به‌سلامت ذخیره می‌شود"},
    {"Working", "در حال کار"},
    {"Command", "فرمان"},
    {"Command palette", "پالت فرمان"},
    {"Switch to light theme", "تغییر به پوستهٔ روشن"},
    {"Switch to dark theme", "تغییر به پوستهٔ تاریک"},
    {"Close tab", "بستن زبانه"},
    {"Close", "بستن"},
    {"Open", "گشودن"},
    {"Open in new tab", "گشودن در زبانهٔ تازه"},
    {"Reveal stored file", "نمایش پروندهٔ ذخیره‌شده"},
    {"Copy path", "رونوشت مسیر"},
    {"Copy text", "رونوشت متن"},
    {"Edit", "ویرایش"},
    {"Edit metadata", "ویرایش فراداده"},
    {"Move to trash", "انتقال به زباله‌دان"},
    {"Restore", "بازگردانی"},
    {"Undo", "واگرد"},
    {"Delete", "حذف"},
    {"Cancel", "انصراف"},
    {"Save", "ذخیره"},
    {"Apply", "اعمال"},
    {"Create", "ساخت"},
    {"New", "تازه"},
    {"Close", "بستن"},
    {"Browse", "گشتن"},
    {"Open", "گشودن"},
    {"Use default", "استفاده از پیش‌فرض"},
    {"Settings", "تنظیمات"},
    {"Appearance", "ظاهر"},
    {"Language", "زبان"},
    {"Calendar", "تقویم"},
    {"English", "انگلیسی"},
    {"Persian", "فارسی"},
    {"Gregorian", "میلادی"},
    {"Jalali", "جلالی"},
    {"Theme", "پوسته"},
    {"Dark", "تاریک"},
    {"Light", "روشن"},
    {"System", "سامانه"},
    {"Metadata only; the stored file is immutable.", "فقط فراداده؛ پروندهٔ ذخیره‌شده تغییرناپذیر است."},
    {"Edit document", "ویرایش سند"},
    {"Edit selection", "ویرایش گزیده"},
    {"Apply tags and a category to the selected documents.",
     "برچسب‌ها و دسته را به سندهای گزیده‌شده اعمال کنید."},
    {"Replace tags with", "جایگزینی برچسب‌ها با"},
    {"Leave empty to keep current tags", "برای نگه‌داشتن برچسب‌های کنونی خالی بگذارید"},
    {"No change", "بدون تغییر"},
    {"Top level", "سطح بالا"},
    {"Name", "نام"},
    {"Parent", "والد"},
    {"Document date", "تاریخ سند"},
    {"Notes", "یادداشت‌ها"},
    {"Separate tags with commas", "برچسب‌ها را با ویرگول جدا کنید"},
    {"Document updated", "سند به‌روز شد"},
    {"Selection updated", "گزیده به‌روز شد"},
    {"Some documents could not be updated", "برخی سندها به‌روز نشدند"},
    {"Category created", "دسته ساخته شد"},
    {"Rename…", "تغییر نام…"},
    {"Delete…", "حذف…"},
    {"Rename category", "تغییر نام دسته"},
    {"Category renamed", "نام دسته تغییر کرد"},
    {"Delete category", "حذف دسته"},
    {"Category deleted", "دسته حذف شد"},
    {"Rename tag", "تغییر نام برچسب"},
    {"Tag renamed", "نام برچسب تغییر کرد"},
    {"Delete tag", "حذف برچسب"},
    {"Tag deleted", "برچسب حذف شد"},
    {"%d document(s) lose this tag.", "%d سند این برچسب را از دست می‌دهد."},
    {"No documents or files are deleted.", "هیچ سند یا پرونده‌ای حذف نمی‌شود."},
    {"%d document(s) move to \"%s\".", "%d سند به «%s» منتقل می‌شود."},
    {"1 subcategory moves up one level.", "۱ زیردسته یک سطح بالا می‌آید."},
    {"%d subcategories move up one level.", "%d زیردسته یک سطح بالا می‌آیند."},
    {"No documents are deleted.", "هیچ سندی حذف نمی‌شود."},
    {"Could not load this document", "این سند بارگذاری نشد"},
    {"New category", "دستهٔ تازه"},
    {"Library folder", "پوشهٔ کتابخانه"},
    {"Folder that holds library.db", "پوشه‌ای که library.db را نگه می‌دارد"},
    {"Choose a library folder", "انتخاب پوشهٔ کتابخانه"},
    {"Switching opens another library; the current one stays on disk untouched.",
     "تغییر کتابخانه، کتابخانهٔ دیگری را می‌گشاید؛ کتابخانهٔ کنونی دست‌نخورده روی دیسک می‌ماند."},
    {"Documents folder", "پوشهٔ سندها"},
    {"Empty keeps files inside the library folder", "خالی‌بودن، پرونده‌ها را در پوشهٔ کتابخانه نگه می‌دارد"},
    {"Choose a folder for stored documents", "انتخاب پوشه برای سندهای ذخیره‌شده"},
    {"Applies to the next start. Existing documents stay where they are.",
     "از اجرای بعدی اعمال می‌شود. سندهای موجود در جای خود می‌مانند."},
    {"Move files on import (instead of copy)", "انتقال پرونده‌ها هنگام درون‌ریزی (به‌جای رونوشت)"},
    {"Back arrow", "پیکان بازگشت"},
    {"In front of tab", "جلوی زبانه"},
    {"Before Library", "پیش از کتابخانه"},
    {"Before Command", "پیش از فرمان"},
    {"Closes the open tab. Saved with the rest of the settings.",
     "زبانهٔ باز را می‌بندد. با دیگر تنظیمات ذخیره می‌شود."},
    {"Thumbnail size (px)", "اندازهٔ بندانگشتی (پیکسل)"},
    {"Page cache (MB)", "انبار صفحه (مگابایت)"},
    {"Trash retention (days)", "نگه‌داشت زباله‌دان (روز)"},
    {"Maximum import size (MB)", "بیشترین اندازهٔ درون‌ریزی (مگابایت)"},
    {"Worker threads (0 = automatic)", "رشته‌های کارگر (۰ = خودکار)"},
    {"Changes to the worker count apply after restarting Jocasta.",
     "تغییر شمار کارگرها پس از راه‌اندازی دوبارهٔ Jocasta اعمال می‌شود."},
    {"Settings saved", "تنظیمات ذخیره شد"},
    {"Stored in config.json in the library.", "در config.json کتابخانه ذخیره می‌شود."},
    {"Keyboard shortcuts", "کلیدهای میان‌بر"},
    {"Import files", "درون‌ریزی پرونده‌ها"},
    {"Focus search", "تمرکز بر جست‌وجو"},
    {"Print the selection or document", "چاپ گزیده یا سند"},
    {"Create a PDF from images", "ساخت PDF از تصاویر"},
    {"This help", "این راهنما"},
    {"Open selected document", "گشودن سند گزیده"},
    {"Move selection to trash", "انتقال گزیده به زباله‌دان"},
    {"Select all results", "گزینش همهٔ نتیجه‌ها"},
    {"Previous / next page", "صفحهٔ پیشین / بعدی"},
    {"Zoom the page", "بزرگ‌نمایی صفحه"},
    {"Fit", "تناسب"},
    {"Fit page", "تناسب صفحه"},
    {"Fit width", "تناسب عرض"},
    {"Fit the page width", "تناسب با عرض صفحه"},
    {"Fit the whole page", "تناسب با تمام صفحه"},
    {"100%", "۱۰۰٪"},
    {"Rotate 90°", "چرخش ۹۰ درجه"},
    {"Next document", "سند بعدی"},
    {"Previous document", "سند پیشین"},
    {"Details", "جزئیات"},
    {"Metadata", "فراداده"},
    {"Metadata unavailable.", "فراداده در دسترس نیست."},
    {"Notes", "یادداشت‌ها"},
    {"Category", "دسته"},
    {"Tags", "برچسب‌ها"},
    {"Added", "افزوده‌شده"},
    {"Size", "اندازه"},
    {"No preview", "بدون پیش‌نمایش"},
    {"Preparing viewer…", "آماده‌سازی نمایشگر…"},
    {"Find in document", "جست‌وجو در سند"},
    {"Copy this page's text", "رونوشت متن این صفحه"},
    {"Page text copied", "متن صفحه رونوشت شد"},
    {"This page has no text layer", "این صفحه لایهٔ متن ندارد"},
    {"Could not copy page text", "متن صفحه رونوشت نشد"},
    {"Page", "صفحه"},
    {"of", "از"},
    {"pages", "صفحه"},
    {"Next", "بعدی"},
    {"Previous", "پیشین"},
    {"Backup", "پشتیبان‌گیری"},
    {"Backup written", "پشتیبان نوشته شد"},
    {"Backup failed", "پشتیبان‌گیری شکست خورد"},
    {"Backup started", "پشتیبان‌گیری آغاز شد"},
    {"Integrity", "یکپارچگی"},
    {"Audit log", "گزارش رخدادها"},
    {"Background jobs running", "کارهای پس‌زمینه در حال اجرا"},
    {"No data yet.", "هنوز داده‌ای نیست."},
    {"Free disk", "دیسک آزاد"},
    {"Duplicates avoided", "تکرارهای پرهیزشده"},
    {"By type", "بر پایهٔ نوع"},
    {"By category", "بر پایهٔ دسته"},
    {"By tag", "بر پایهٔ برچسب"},
    {"By year", "بر پایهٔ سال"},
    {"Documents", "سندها"},
    {"Last integrity check", "واپسین بررسی یکپارچگی"},
    {"Rules", "قاعده‌ها"},
    {"Classification rules", "قاعده‌های دسته‌بندی"},
    {"Rules applied", "قاعده‌ها اعمال شد"},
    {"Move selection to trash", "انتقال گزیده به زباله‌دان"},
    {"Moved to trash", "به زباله‌دان منتقل شد"},
    {"Restore", "بازگردانی"},
    {"Close", "بستن"},
    {"Print", "چاپ"},
    {"Paper", "کاغذ"},
    {"Copies", "رونوشت‌ها"},
    {"Landscape", "افقی"},
    {"Portrait", "عمودی"},
    {"Margin (mm)", "حاشیه (میلی‌متر)"},
    {"Header", "سرصفحه"},
    {"Footer", "پاصفحه"},
    {"Page numbers", "شمارهٔ صفحه"},
    {"Print the selection or document", "چاپ گزیده یا سند"},
    {"Export PDF…", "برون‌بری PDF…"},
    {"Composing the print job…", "آماده‌سازی کار چاپ…"},
    {"No printers found. Export to PDF instead.", "چاپگری یافت نشد. به‌جای آن PDF برون‌بری کنید."},
    {"Print", "چاپ"},
    {"Scan", "اسکن"},
    {"Create PDF", "ساخت PDF"},
    {"Add image", "افزودن تصویر"},
    {"Add an image", "افزودن تصویر"},
    {"Add folder", "افزودن پوشه"},
    {"Add every image in a folder", "افزودن همهٔ تصاویر یک پوشه"},
    {"Drag rows to reorder the pages", "ردیف‌ها را برای بازچینش صفحه‌ها بکشید"},
    {"Crop", "برش"},
    {"Rotate", "چرخش"},
    {"Grayscale", "خاکستری"},
    {"Brightness", "روشنایی"},
    {"Contrast", "کنتراست"},
    {"Auto", "خودکار"},
    {"Custom", "سفارشی"},
    {"Image size", "اندازهٔ تصویر"},
    {"Page size", "اندازهٔ صفحه"},
    {"Preview", "پیش‌نمایش"},
    {"Done", "انجام شد"},
    {"Back", "بازگشت"},
    {"Next: Organize", "بعدی: سازمان‌دهی"},
    {"Organize", "سازمان‌دهی"},
    {"PDF created", "PDF ساخته شد"},
    {"Could not create the PDF", "PDF ساخته نشد"},
    {"Only images can be edited", "فقط تصاویر ویرایش‌شدنی‌اند"},
    {"Could not open that folder", "آن پوشه گشوده نشد"},
    {"No images in that folder", "تصویری در آن پوشه نیست"},
    {"No images yet", "هنوز تصویری نیست"},
    {"Duplicate", "تکرار"},
    {"Copies and sheets", "رونوشت‌ها و برگه‌ها"},
    {"Destination", "مقصد"},
    {"Paper", "کاغذ"},
    {"Pages per sheet", "صفحه در برگه"},
    {"One PDF per page", "یک PDF برای هر صفحه"},
    {"Every page becomes its own document in the library.",
     "هر صفحه سند جداگانه‌ای در کتابخانه می‌شود."},
    {"Every page takes its image's aspect ratio.", "هر صفحه نسبت ابعاد تصویر خود را می‌گیرد."},
    {"All pages become one PDF document.", "همهٔ صفحه‌ها یک سند PDF می‌شوند."},
    {"Each image is scaled to fit inside the margins.", "هر تصویر برای جاگرفتن در حاشیه‌ها مقیاس می‌شود."},
    {"Images are embedded losslessly; the text stays sharp at any zoom.",
     "تصاویر بدون افت جاسازی می‌شوند؛ متن در هر بزرگ‌نمایی تیز می‌ماند."},
    {"Export PDF", "برون‌بری PDF"},
    {"Page %d", "صفحهٔ %d"},
    {"Page", "صفحه"},
    {"pages", "صفحه"},
    {"Preparing", "آماده‌سازی"},
    {"Preparing preview…", "آماده‌سازی پیش‌نمایش…"},
    {"No separate sheets found in this image", "برگهٔ جدایی در این تصویر یافت نشد"},
    {"Clear shadows", "پاک‌سازی سایه‌ها"},
    {"Crop, enhance and clear shadows", "برش، بهبود و پاک‌سازی سایه‌ها"},
    {"Auto-crop the border", "برش خودکار حاشیه"},
    {"Edge sensitivity", "حساسیت لبه"},
    {"Enhance contrast", "افزایش کنتراست"},
    {"Enhance amount", "میزان بهبود"},
    {"Preview shows the cleaned page.", "پیش‌نمایش صفحهٔ پاک‌سازی‌شده را نشان می‌دهد."},
    {"Preview shows the straightened, cleaned page.", "پیش‌نمایش صفحهٔ صاف‌شده و پاک‌سازی‌شده را نشان می‌دهد."},
    {"Drag the four corners onto the page; it is squared up when saved.",
     "چهار گوشه را روی صفحه بکشید؛ هنگام ذخیره صاف می‌شود."},
    {"Drag the handles; the rest of the image is removed.", "دسته‌ها را بکشید؛ باقی تصویر حذف می‌شود."},
    {"Drag the handles; the rest of the page is removed.", "دسته‌ها را بکشید؛ باقی صفحه حذف می‌شود."},
    {"Done cropping", "برش انجام شد"},
    {"Done straightening", "صاف‌سازی انجام شد"},
    {"Edit image", "ویرایش تصویر"},
    {"Crop…", "برش…"},
    {"Straighten…", "صاف‌سازی…"},
    {"This page is view-only.", "این صفحه فقط خواندنی است."},
    {"This library uses the selected language.", "این کتابخانه زبان برگزیده را به کار می‌برد."},
    {"Restart to apply the language to every window.", "برای اعمال زبان به همهٔ پنجره‌ها دوباره راه‌اندازی کنید."},
    {"Action", "اقدام"},
    {"Add tag", "افزودن برچسب"},
    {"Select a tag", "برچسبی را انتخاب کنید"},
    {"Applying rules…", "در حال اعمال قاعده‌ها…"},
    {"Check library integrity", "بررسی یکپارچگی کتابخانه"},
    {"Checks stored originals against the database.", "اصل‌های ذخیره‌شده را با پایگاه داده می‌سنجد."},
    {"Contains", "شامل"},
    {"Copying…", "در حال رونوشت…"},
    {"Create PDF from images…", "ساخت PDF از تصاویر…"},
    {"Create PDF from selected images", "ساخت PDF از تصاویر گزیده"},
    {"Detail", "جزئیات"},
    {"document(s) selected", "سند گزیده‌شده"},
    {"Dry run started", "اجرای آزمایشی آغاز شد"},
    {"Enabled", "فعال"},
    {"Equals", "برابر"},
    {"Extension", "پسوند"},
    {"Extracted text", "متن استخراج‌شده"},
    {"Filename", "نام پرونده"},
    {"hash", "درهم‌سازی"},
    {"Hash", "درهم‌سازی"},
    {"Help", "راهنما"},
    {"Issue", "مشکل"},
    {"Library integrity", "یکپارچگی کتابخانه"},
    {"Maintenance", "نگهداری"},
    {"Match field", "میدان تطبیق"},
    {"Match type", "نوع تطبیق"},
    {"MIME type", "نوع MIME"},
    {"missing", "گمشده"},
    {"Missing", "گمشده"},
    {"New rule", "قاعدهٔ تازه"},
    {"Next page", "صفحهٔ بعدی"},
    {"No category", "بدون دسته"},
    {"No problems found", "مشکلی یافت نشد"},
    {"No tag", "بدون برچسب"},
    {"Open storage dashboard", "گشودن داشبورد ذخیره‌سازی"},
    {"Organization", "سازمان‌دهی"},
    {"Orphan", "یتیم"},
    {"orphans", "یتیم"},
    {"Orphans", "یتیم‌ها"},
    {"Path", "مسیر"},
    {"Pattern", "الگو"},
    {"Previous page", "صفحهٔ پیشین"},
    {"Print…", "چاپ…"},
    {"Print this document (Ctrl P)", "چاپ این سند (Ctrl P)"},
    {"Priority", "اولویت"},
    {"Regex", "عبارت باقاعده"},
    {"Rule saved", "قاعده ذخیره شد"},
    {"Rules run in priority order. A dry run previews changes before applying.",
     "قاعده‌ها به ترتیب اولویت اجرا می‌شوند. اجرای آزمایشی تغییرها را پیش از اعمال نشان می‌دهد."},
    {"Run classification (dry run)", "اجرای دسته‌بندی (آزمایشی)"},
    {"Save a library backup", "ذخیرهٔ پشتیبان کتابخانه"},
    {"Scanned", "پیمایش‌شده"},
    {"Scroll", "پیمایش"},
    {"Search index rebuild queued", "بازسازی نمایهٔ جست‌وجو در صف قرار گرفت"},
    {"Select one or more images first", "نخست یک یا چند تصویر برگزینید"},
    {"Set category", "تعیین دسته"},
    {"Show document metadata", "نمایش فرادادهٔ سند"},
    {"size", "اندازه"},
    {"Source folder", "پوشهٔ مبدأ"},
    {"Stored size", "اندازهٔ ذخیره‌شده"},
    {"The trashed files and their rows are deleted permanently.",
     "پرونده‌های زباله‌دان و ردیف‌هایشان برای همیشه حذف می‌شوند."},
    {"Time", "زمان"},
    {"Toggle theme", "تغییر پوسته"},
    {"Trash purged", "زباله‌دان پاک شد"},
    {"Zoom in", "بزرگ‌نمایی"},
    {"Zoom out", "کوچک‌نمایی"},
    /* Print dialog */
    {"Select a document to print", "سندی را برای چاپ برگزینید"},
    {"%s documents", "%s سند"},
    {"Export print output", "برون‌بری خروجی چاپ"},
    {"Exported %s", "%s برون‌بری شد"},
    {"Sheet %s of %s", "برگهٔ %s از %s"},
    {"offline", "آفلاین"},
    {"ready", "آماده"},
    {"default", "پیش‌فرض"},
    {"Refresh printers", "تازه‌سازی چاپگرها"},
    {"Sheets", "برگه‌ها"},
    {"all", "همه"},
    {"Width (mm)", "عرض (میلی‌متر)"},
    {"Height (mm)", "ارتفاع (میلی‌متر)"},
    {"Fill", "پر کردن"},
    {"Scale", "مقیاس"},
    {"Scale (%)", "مقیاس (٪)"},
    {"Header text", "متن سرصفحه"},
    {"Footer text", "متن پاصفحه"},
    {"optional", "اختیاری"},
    {"Single-sided", "یک‌رو"},
    {"Long edge", "لبهٔ بلند"},
    {"Short edge", "لبهٔ کوتاه"},
    {"Duplex is passed to the printer driver; the exported PDF is single-sided.",
     "دوطرفه به راه‌انداز چاپگر سپرده می‌شود؛ PDF برون‌بری‌شده یک‌رو است."},
    {"Compose, preview and send to the printer.", "آماده کنید، پیش‌نمایش بگیرید و به چاپگر بفرستید."},
    {"Sent to the printer", "به چاپگر فرستاده شد"},
    {"Print job sent", "کار چاپ فرستاده شد"},
    {"Printing failed", "چاپ ناموفق بود"},
    {"Retry preview", "تلاش دوبارهٔ پیش‌نمایش"},
    {"The preview is composed from the same sheets that print.",
     "پیش‌نمایش از همان برگه‌هایی ساخته می‌شود که چاپ می‌شوند."},
    /* Scan wizard */
    {"Images", "تصاویر"},
    {"Process", "پردازش"},
    {"Added %s image(s); %s skipped", "%s تصویر افزوده شد؛ %s رد شد"},
    {"That is the most pages one PDF can hold",
     "این بیشترین شمار صفحه‌ای است که یک PDF می‌تواند داشته باشد"},
    {"Added %s image(s)", "%s تصویر افزوده شد"},
    {"Not enough room left for every piece", "برای همهٔ قطعه‌ها جای کافی نمانده است"},
    {"Split into %s pages", "به %s صفحه بخش شد"},
    {"Add photos or scans of the pages you want in the PDF.",
     "عکس‌ها یا اسکن صفحه‌هایی را که می‌خواهید در PDF باشند بیفزایید."},
    {"Remove this page", "حذف این صفحه"},
    {"Page %s", "صفحهٔ %s"},
    {"Preview unavailable for this file.", "پیش‌نمایش این پرونده در دسترس نیست."},
    {"Preview is the processed page as it will sit in the PDF.",
     "پیش‌نمایش، صفحهٔ پردازش‌شده را همان‌گونه که در PDF می‌نشیند نشان می‌دهد."},
    {"Left", "چپ"},
    {"Right", "راست"},
    {"Strength", "شدت"},
    {"Reset crop", "بازنشانی برش"},
    {"Apply processing to all pages", "اعمال پردازش بر همهٔ صفحه‌ها"},
    {"Several documents in one image", "چند سند در یک تصویر"},
    {"Cut this page into one page per sheet.", "این صفحه را به یک صفحه برای هر برگه ببُرید."},
    {"Split this scan", "بخش‌کردن این اسکن"},
    {"Clear split", "پاک‌کردن بخش‌بندی"},
    {"Scanned document", "سند اسکن‌شده"},
    {"%s page(s), %s", "%s صفحه، %s"},
    {"image sized", "اندازهٔ تصویر"},
    {"Select, clean up and file the pages.", "صفحه‌ها را برگزینید، پاک‌سازی کنید و بایگانید."},
    {"Those pages already exist in the library", "آن صفحه‌ها از پیش در کتابخانه هستند"},
    {"Cancelled", "لغو شد"},
    /* Image editor */
    {"The stored image is missing", "تصویر ذخیره‌شده گم شده است"},
    {"Saved as a new image; the original stays as it is.",
     "به‌صورت تصویری تازه ذخیره می‌شود؛ اصل دست‌نخورده می‌ماند."},
    {"This image could not be opened", "این تصویر گشوده نشد"},
    {"Shadow amount", "میزان سایه"},
    {"Auto picks the shadow, contrast and brightness amounts.",
     "حالت خودکار میزان سایه، کنتراست و روشنایی را برمی‌گزیند."},
    {"Straighten page…", "صاف‌سازی صفحه…"},
    {"Reset corners", "بازنشانی گوشه‌ها"},
    {"Reset", "بازنشانی"},
    {"Save as new image", "ذخیره به‌صورت تصویر تازه"},
    {"Saved in place; the original is kept and can be restored.",
     "در همان‌جا ذخیره می‌شود؛ اصل می‌ماند و می‌توان بازگرداند."},
    {"Colour", "رنگی"},
    {"Enhanced", "بهبودیافته"},
    {"Grey", "خاکستری"},
    {"Black & white", "سیاه و سفید"},
    {"Ink saver", "صرفه‌جویی جوهر"},
    {"Output", "خروجی"},
    {"Preset", "پیش‌تنظیم"},
    {"Receipt", "رسید"},
    {"Whiteboard", "تختهٔ سپید"},
    {"Book page", "صفحهٔ کتاب"},
    {"ID card", "کارت شناسایی"},
    {"Photo", "عکس"},
    {"Crop presets", "پیش‌تنظیم‌های برش"},
    {"Free", "آزاد"},
    {"1:1", "۱:۱"},
    {"4:3", "۴:۳"},
    {"ID-1", "ID-1"},
    {"Shape", "شکل"},
    {"Gamma", "گاما"},
    {"Sharpen", "تیزکردن"},
    {"Denoise", "نویززدایی"},
    {"Show-through", "نمای پشت برگه"},
    {"Auto white balance", "توازن سفید خودکار"},
    {"Redact…", "پوشاندن…"},
    {"Done redacting", "پوشاندن انجام شد"},
    {"Clear redactions (%d)", "پاک‌کردن پوشش‌ها (%d)"},
    {"Cover private parts of the page with white",
     "بخش‌های خصوصی صفحه را با سفید بپوشانید"},
    {"Flip", "آینه"},
    {"Mirror left to right", "آینهٔ چپ به راست"},
    {"Mirror top to bottom", "آینهٔ بالا به پایین"},
    {"Redo", "ازنو"},
    {"Go back one step", "یک گام به عقب"},
    {"Repeat the step", "تکرار گام"},
    {"Show original", "نمایش اصل"},
    {"Original", "اصل"},
    {"Go back to the untouched original", "بازگشت به اصل دست‌نخورده"},
    {"Reverting…", "در حال بازگرداندن…"},
    {"Auto page", "صفحهٔ خودکار"},
    {"Detect on all pages", "تشخیص روی همهٔ صفحه‌ها"},
    {"This page needs a check: the outline was unclear.",
     "این صفحه بررسی می‌خواهد: لبه روشن نبود."},
    /* Library, storage and viewer labels gathered after the first pass. */
    {"Ascending", "صعودی"},
    {"Audio", "صدا"},
    {"Category filter", "صافی دسته"},
    {"Check", "بررسی"},
    {"Checking…", "در حال بررسی…"},
    {"Clear selection", "پاک‌کردن انتخاب"},
    {"Create a PDF from images (Ctrl Shift P)", "ساخت PDF از تصاویر (Ctrl Shift P)"},
    {"Create a PDF from the selected images", "ساخت PDF از تصاویر انتخاب‌شده"},
    {"Date", "تاریخ"},
    {"Descending", "نزولی"},
    {"Dimensions", "ابعاد"},
    {"Dry run", "اجرای آزمایشی"},
    {"Dry-run preview", "پیش‌نمایش اجرای آزمایشی"},
    {"First page", "صفحهٔ نخست"},
    {"Full hash", "هش کامل"},
    {"Image", "تصویر"},
    {"Last page", "صفحهٔ آخر"},
    {"List view", "نمای فهرست"},
    {"Moved to category", "به دسته منتقل شد"},
    {"Document returned to its category", "سند به دستهٔ پیشین بازگشت"},
    {"%d documents returned to their categories", "%d سند به دسته‌های پیشین بازگشتند"},
    {"Move selection to trash (Delete)", "انتقال انتخاب به زباله‌دان (Delete)"},
    {"Nothing selected", "چیزی انتخاب نشده است"},
    {"Pages", "صفحه‌ها"},
    {"Page %s of %s", "صفحهٔ %s از %s"},
    {"%s–%s of %s%s", "%s–%s از %s%s"},
    {"%s selected", "%s انتخاب‌شده"},
    {"All %s selected", "همهٔ %s انتخاب شد"},
    {"Copy %s paths", "رونوشت %s مسیر"},
    {"Edit %s documents", "ویرایش %s سند"},
    {"Move %s to trash", "انتقال %s به زباله‌دان"},
    {"Restore %s", "بازگرداندن %s"},
    {"%d selected", "%d انتخاب‌شده"},
    {"Print selection (Ctrl P)", "چاپ انتخاب (Ctrl P)"},
    {"Purge", "پاک‌سازی"},
    {"Purge trash", "پاک‌سازی زباله‌دان"},
    {"Rebuild search index", "بازسازی نمایهٔ جست‌وجو"},
    {"Refresh", "تازه‌سازی"},
    {"Relevance", "ارتباط"},
    {"Rendering page…", "در حال رسم صفحه…"},
    {"Restore selection (Ctrl Shift R)", "بازگرداندن انتخاب (Ctrl Shift R)"},
    {"Rotation", "چرخش"},
    {"Save rule", "ذخیرهٔ قاعده"},
    {"Scanned documents; rows below would change.", "سندهای اسکن‌شده؛ ردیف‌های زیر تغییر می‌کنند."},
    {"Search words, \"phrases\", tag:name, type:pdf, size:>5mb",
     "جست‌وجوی واژه‌ها، «عبارت‌ها»، tag:name، type:pdf، size:>5mb"},
    {"Select a document to see its details and preview.",
     "سندی را برای دیدن جزئیات و پیش‌نمایش انتخاب کنید."},
    {"Select a rule to edit or create a new one.",
     "قاعده‌ای را برای ویرایش انتخاب کنید یا تازه‌ای بسازید."},
    {"Tag filter", "صافی برچسب"},
    {"Text", "متن"},
    {"This document could not be opened", "این سند باز نشد"},
    {"This month", "این ماه"},
    {"This week", "این هفته"},
    {"This year", "این سال"},
    {"Thumbnail grid", "شبکهٔ بندانگشتی"},
    {"Today", "امروز"},
    {"Video", "ویدیو"},
    {"searching…", "در حال جست‌وجو…"},
};

#define CATALOG_COUNT (sizeof kCatalog / sizeof kCatalog[0])

/* CUI components that draw their own text read this table instead of the app
 * catalog: month and weekday names come from the Jalali adapter's pairing. */
static const cui_strings kCuiPersian = {
    .month = {"ژانویه", "فوریه", "مارس", "آوریل", "مه", "ژوئن",
              "ژوئیه", "اوت", "سپتامبر", "اکتبر", "نوامبر", "دسامبر"},
    .month_short = {"ژانویه", "فوریه", "مارس", "آوریل", "مه", "ژوئن",
                    "ژوئیه", "اوت", "سپتامبر", "اکتبر", "نوامبر", "دسامبر"},
    .weekday = {"دوشنبه", "سه‌شنبه", "چهارشنبه", "پنجشنبه", "جمعه", "شنبه", "یکشنبه"},
    .weekday_short = {"دو", "سه", "چهار", "پنج", "جمعه", "شنبه", "یک"},
    .weekday_min = {"۲", "۳", "۴", "۵", "ج", "ش", "ی"},
    .today = "امروز",
    .add_filter = "صافی",
    .total = "مجموع",
    .digit = {"۰", "۱", "۲", "۳", "۴", "۵", "۶", "۷", "۸", "۹"},
    .decimal = "٫",
};
#define TABLE_SIZE 1024

static struct {
    const char *en;
    const char *fa;
} g_table[TABLE_SIZE];
static jn_lib *g_lib;
static int g_rtl;
static int g_initialized;
static int g_font_loaded;

static uint32_t hash_text(const char *text) {
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        hash ^= *p;
        hash *= 16777619u;
    }
    return hash;
}

static void catalog_build(void) {
    if (g_initialized) return;
    g_initialized = 1;
    for (size_t i = 0; i < CATALOG_COUNT; i++) {
        uint32_t at = hash_text(kCatalog[i].en) & (TABLE_SIZE - 1);
        while (g_table[at].en) at = (at + 1) & (TABLE_SIZE - 1);
        g_table[at].en = kCatalog[i].en;
        g_table[at].fa = kCatalog[i].fa;
    }
}

/* The table stores strings, not catalog indices. Return the translation by
 * looking up the same slot again; a separate function avoids exposing it. */
static const char *lookup(const char *en) {
    uint32_t at = hash_text(en) & (TABLE_SIZE - 1);
    for (int probes = 0; probes < TABLE_SIZE; probes++) {
        if (!g_table[at].en) return NULL;
        if (strcmp(g_table[at].en, en) == 0) return g_table[at].fa;
        at = (at + 1) & (TABLE_SIZE - 1);
    }
    return NULL;
}

void i18n_init(app *a) {
    catalog_build();
    g_lib = a ? a->lib : NULL;
    g_rtl = g_lib ? jn_locale_rtl(g_lib) : 0;
    /* CUI's own components (filter bar, date picker) read this table. */
    if (a && a->window) {
        cui_ctx *ui = cui_app_ui(a->window);
        if (ui) {
            cui_set_direction(ui, g_rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_LTR);
            cui_set_strings(ui, g_rtl ? &kCuiPersian : NULL);
        }
        if (ui && !g_font_loaded) {
            g_font_loaded = 1;
            cui_font persian = cui_font_load_memory(ui, jocasta_font_vazirmatn,
                                                    jocasta_font_vazirmatn_len, false);
            if (persian >= 0) {
                cui_font_add_fallback(ui, CUI_FONT_BODY, persian);
                cui_font_add_fallback(ui, CUI_FONT_MEDIUM, persian);
                cui_font_add_fallback(ui, CUI_FONT_DISPLAY, persian);
                cui_font_add_fallback(ui, CUI_FONT_MONO, persian);
            }
        }
    }
}

void i18n_reload(app *a) {
    i18n_init(a);
}

bool i18n_rtl(void) { return g_rtl != 0; }

const char *i18n_tr(const char *text) {
    if (!text || !g_rtl) return text;
    catalog_build();
    const char *translated = lookup(text);
    if (translated) return translated;
    const char *mark = strstr(text, "###");
    if (mark && mark != text) {
        static char buffers[16][1024];
        static int next;
        size_t prefix = (size_t)(mark - text);
        if (prefix >= sizeof buffers[0]) return text;
        char key[1024];
        memcpy(key, text, prefix);
        key[prefix] = '\0';
        translated = lookup(key);
        if (translated) {
            char *out = buffers[next++ & 15];
            snprintf(out, sizeof buffers[0], "%s%s", translated, mark);
            return out;
        }
    }
    return text;
}

const char *i18n_date(const char *iso, char *buf, size_t cap) {
    if (!g_lib || !iso || !buf || cap == 0) {
        if (buf && cap) snprintf(buf, cap, "%s", iso ? iso : "");
        return buf;
    }
    if (jn_format_date(g_lib, iso, 0, buf, (int)cap).code != JN_OK)
        snprintf(buf, cap, "%s", iso);
    return buf;
}

const char *i18n_timestamp(const char *iso, char *buf, size_t cap) {
    if (!g_lib || !iso || !buf || cap == 0) {
        if (buf && cap) snprintf(buf, cap, "%s", iso ? iso : "");
        return buf;
    }
    if (jn_format_timestamp(g_lib, iso, buf, (int)cap).code != JN_OK)
        snprintf(buf, cap, "%s", iso);
    return buf;
}

const char *i18n_number(int64_t value, char *buf, size_t cap) {
    if (!g_lib || !buf || cap == 0) {
        if (buf && cap) snprintf(buf, cap, "%lld", (long long)value);
        return buf;
    }
    if (jn_format_number(g_lib, value, buf, (int)cap).code != JN_OK)
        snprintf(buf, cap, "%lld", (long long)value);
    return buf;
}

const char *i18n_decimal(const char *preset, char *buf, size_t cap) {
    if (!preset || !buf || cap == 0) return preset ? preset : "";
    if (!g_lib) { snprintf(buf, cap, "%s", preset); return buf; }
    if (jn_format_decimal(g_lib, preset, buf, (int)cap).code != JN_OK)
        snprintf(buf, cap, "%s", preset);
    return buf;
}
