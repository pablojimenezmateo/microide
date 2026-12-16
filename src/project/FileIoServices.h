#pragma once

#include "project/BackgroundGatherService.h"
#include "project/FileReadService.h"
#include "project/FileWriteService.h"

namespace microide::project {

struct FileIoServices {
  FileReadService reads;
  FileWriteService writes;
  FileReadService compare_builds;
  BackgroundGatherService gathers;
};

}
