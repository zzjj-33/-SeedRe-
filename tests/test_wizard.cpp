#include "tiny_test.h"
#include "gui/wizard.h"

using namespace wizard;

TEST(wizard_paths_and_guards) {
    for (Task t : {Task::Install, Task::Restore, Task::Backup, Task::Boot}) {
        const bool save = t == Task::Backup;
        CHECK(first(t) == (save ? Page::Partition : Page::File));
        CHECK(second(t) == (save ? Page::File : Page::Partition));
        State f;
        f.task = t;
        CHECK(!f.canNext());
        CHECK(!f.canRun());
        f.open(t);
        CHECK(!f.canNext());
        f.partition = true;
        CHECK(f.canNext() == save);
        f.file = true;
        CHECK(f.next());
        CHECK(f.page == second(t));
        CHECK(!f.canRun());
        CHECK(f.next());
        CHECK(f.page == Page::Review);
        CHECK(!f.canNext());
        CHECK(!f.canRun());
        f.checked = true;
        CHECK(f.canRun());
        f.busy = true;
        CHECK(!f.canRun());
        CHECK(!f.back());
        f.busy = false;
        f.partition = false;
        CHECK(!f.canRun());
        f.partition = true;
        f.file = false;
        CHECK(!f.canRun());
        f.file = true;
        f.advanced();
        if (t!=Task::Boot) {
            CHECK(!f.canRun());
            CHECK(f.back());
        } else {
            CHECK(f.page==Page::Review);
            f.checked=false;
        }
        CHECK(f.page == Page::Review);
        CHECK(!f.canRun());
        CHECK(f.back());
        CHECK(f.page == second(t));
        CHECK(f.back());
        CHECK(f.page == first(t));
        CHECK(f.back());
        CHECK(f.page == Page::Home);
        CHECK(!f.canRun());
    }
}

TEST(wizard_no_accidental_actions) {
    State f;
    f.file = f.partition = f.checked = true;
    for (Page p : {Page::Home, Page::Help, Page::Tools, Page::Group,
                   Page::File, Page::Partition, Page::Advanced}) {
        f.page = p;
        CHECK(!f.canRun());
    }
    f.page = Page::Review;
    f.open(Task::Backup);
    CHECK(!f.checked);
    CHECK(!f.file);
    CHECK(!f.canRun());
    CHECK(!f.acceptDrop());
    f.open(Task::Install);
    CHECK(f.acceptDrop());
    f.busy = true;
    CHECK(!f.acceptDrop());
    f.busy = false;
    f.page = Page::Review;
    CHECK(!f.acceptDrop());
}

TEST(wizard_preview_matches_actual_backup_name) {
    CHECK(outputPath(L"D:\\dir.one\\test.esd", true, 0) == L"D:\\dir.one\\test.zje");
    CHECK(outputPath(L"D:\\dir.one\\test", true, 1) == L"D:\\dir.one\\test.zje");
    CHECK(outputPath(L"D:\\dir.one\\test.ZJE", false, 0) == L"D:\\dir.one\\test.esd");
    CHECK(outputPath(L"D:\\test.zje", false, 2) == L"D:\\test.wim");
    CHECK(outputPath(L"D:\\test.wim", false, 2) == L"D:\\test.wim");
    CHECK(outputPath(L"", true, 1).empty());
}

TEST(wizard_backup_name_validation_and_verify_scope) {
    CHECK(checkSavePath(L"", L"C:/",false)==SaveProblem::Missing);
    CHECK(checkSavePath(L"C:/test.wim",L"c:/",false)==SaveProblem::SameVolume);
    CHECK(checkSavePath(L"\\\\?\\C:\\abc.wim",L"c:/",true)==SaveProblem::SameVolume);
    for (const auto* s:{L"D:abc.esd", L".esd", L"D:\\.wim", L"\\\\host\\temp.wim",
                    L"..\\a.wim",L"D:\\foo\\..\\a.esd",L"D:\\a.wim:alt.wim",L"D:\\a?.wim"})
        CHECK(checkSavePath(s, L"C:/",false)==SaveProblem::Incomplete);
    for (const auto* s:{L"D:/dir.ectory/save.WIM",L"E:\\a.esd",L"\\\\host\\temp\\file.wim",
                    L"\\\\?\\UNC\\host\\temp\\file.esd", L"\\\\?\\d:\\dir\\abc.wim"})
        CHECK(checkSavePath(s, L"C:/",false)==SaveProblem::None);
    CHECK(checkSavePath(L"X:\\abc.zje",L"C:/",false)==SaveProblem::WrongType);
    CHECK(checkSavePath(L"X:\\abc.txt",L"C:/",true)==SaveProblem::WrongType);
    CHECK(checkSavePath(L"X:\\abc.zje",L"C:/",true)==SaveProblem::None);
    State f;
    f.open(Task::Verify);
    f.file=f.partition=f.checked=true;
    CHECK(!f.next());
    f.page=Page::Review;
    CHECK(!f.canRun());
}
