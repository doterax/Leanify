#ifndef FORMATS_XML_H_
#define FORMATS_XML_H_

#include <pugixml/pugixml.hpp>

#include "format.h"

extern bool is_verbose;

class Xml : public Format {
 public:
  Xml(void* p, size_t s, int depth = 1);

  bool IsValid() const {
    return is_valid_;
  }

  size_t Leanify(size_t size_leanified = 0) override;

 private:
  bool is_valid_;
  // The document references entities other than the 5 predefined ones (declared in a DTD). pugixml leaves them
  // unexpanded and would escape their '&' on output, so such documents are left untouched.
  bool has_unresolved_entities_ = false;
  pugi::xml_document doc_;
  pugi::xml_encoding encoding_;
};

#endif  // FORMATS_XML_H_
